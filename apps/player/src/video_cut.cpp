#include "video_cut.h"

#include "core/log.h"
#include "nal_units.h"
#include "protocols/async_file_writer.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <queue>
#include <system_error>
#include <utility>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
}

namespace fs = std::filesystem;

namespace video_cut {

  namespace {
    constexpr Logger kLog("cut");
    constexpr double kFade = 0.004; // of the sound at a cut: too short to hear, long enough to make no click
    constexpr int kQuieter = 8; // of an encoder's notes: its warnings are shown, how it works is not
    constexpr const char* kQuality = "17"; // x264 and x265: no difference to see
    constexpr double kMostAlone = 20.0; // seconds of HEVC pictures that are made again among copied ones

    template <auto Free> struct FreeByAddress {
      template <typename T> void operator()(T* value) const { Free(&value); }
    };
    using Packet = std::unique_ptr<AVPacket, FreeByAddress<av_packet_free>>;
    using Frame = std::unique_ptr<AVFrame, FreeByAddress<av_frame_free>>;
    using Input = std::unique_ptr<AVFormatContext, FreeByAddress<avformat_close_input>>;
    using CodecContext = std::unique_ptr<AVCodecContext, FreeByAddress<avcodec_free_context>>;
    using Graph = std::unique_ptr<AVFilterGraph, FreeByAddress<avfilter_graph_free>>;
    using Resampler = std::unique_ptr<SwrContext, FreeByAddress<swr_free>>;
    struct CloseOutput {
      void operator()(AVFormatContext* output) const {
        if (output->pb != nullptr && (output->oformat->flags & AVFMT_NOFILE) == 0) {
          avio_closep(&output->pb);
        }
        avformat_free_context(output);
      }
    };
    using Output = std::unique_ptr<AVFormatContext, CloseOutput>;

    struct Failure {
      Error error = Error::Failed;
      std::string detail;
    };

    [[noreturn]] void fail(Error error, std::string detail) { throw Failure{error, std::move(detail)}; }

    int good(int code, const char* what) {
      if (code < 0) {
        char text[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(code, text, sizeof text);
        fail(code == AVERROR(ENOSPC) ? Error::NoRoom : Error::Failed, std::format("{}: {}", what, text));
      }
      return code;
    }

    template <typename T> T* there(T* value, const char* what) {
      if (value == nullptr) {
        fail(Error::Failed, std::format("{}: none", what));
      }
      return value;
    }

    Packet newPacket() { return Packet(there(av_packet_alloc(), "packet")); }
    Frame newFrame() { return Frame(there(av_frame_alloc(), "frame")); }

    nal::View view(const AVPacket& packet) { return {packet.data, static_cast<std::size_t>(std::max(0, packet.size))}; }

    // One reader of a file. Several stand in one file at a time: pictures, each sound and each subtitle go on by themselves.
    class Reader {
    public:
      Reader(const fs::path& file, const std::atomic<bool>& stop) : m_stop(stop) {
        AVFormatContext* context = there(avformat_alloc_context(), "input");
        context->interrupt_callback = {
            .callback = [](void* flag) { return static_cast<const std::atomic<bool>*>(flag)->load() ? 1 : 0; },
            .opaque = const_cast<std::atomic<bool>*>(&stop)};
        // frees the context when it fails
        if (const int code = avformat_open_input(&context, file.c_str(), nullptr, nullptr); code < 0) {
          fail(Error::Unreadable, "open");
        }
        m_input.reset(context);
        if (avformat_find_stream_info(context, nullptr) < 0) {
          fail(Error::Unreadable, "streams");
        }
        for (unsigned i = 0; i < context->nb_streams; ++i) {
          context->streams[i]->discard = AVDISCARD_ALL;
        }
      }

      [[nodiscard]] AVFormatContext& input() const { return *m_input; }
      [[nodiscard]] std::vector<int> streams(AVMediaType kind) const {
        std::vector<int> out;
        for (unsigned i = 0; i < m_input->nb_streams; ++i) {
          const AVStream& stream = *m_input->streams[i];
          if (stream.codecpar->codec_type == kind && (stream.disposition & (AV_DISPOSITION_ATTACHED_PIC | AV_DISPOSITION_TIMED_THUMBNAILS)) == 0) {
            out.push_back(static_cast<int>(i));
          }
        }
        return out;
      }
      void use(int index) {
        m_index = index;
        m_input->streams[index]->discard = AVDISCARD_DEFAULT;
      }
      [[nodiscard]] AVStream& stream() const { return *m_input->streams[m_index]; }
      // Seconds as the player counts them: from the first picture or sound of the file. What a sound codec puts before its
      // beginning is not one.
      [[nodiscard]] double seconds(std::int64_t stamp) const {
        return static_cast<double>(stamp) * av_q2d(stream().time_base) - start();
      }
      [[nodiscard]] double start() const {
        return m_input->start_time != AV_NOPTS_VALUE ? std::max(0.0, static_cast<double>(m_input->start_time) / AV_TIME_BASE) : 0.0;
      }
      // To the last place at or before `at` that can be decoded from. A container goes by the order of decoding: the picture
      // it finds may be shown after `at`, and then the one before it is the place.
      void seek(double at) {
        for (double target = at, step = 0.5; seekTo(target) && target > 0.0; target = std::max(0.0, target - step), step *= 2.0) {
          const Packet first = read();
          if (first != nullptr && seconds(first->pts) <= at && seekTo(target)) {
            return;
          }
        }
        good(av_seek_frame(m_input.get(), m_index, 0, AVSEEK_FLAG_BACKWARD | AVSEEK_FLAG_ANY), "seek");
      }
      // Null at the end.
      Packet read() {
        Packet packet = newPacket();
        for (;;) {
          if (m_stop) {
            fail(Error::Stopped, {});
          }
          const int code = av_read_frame(m_input.get(), packet.get());
          if (code == AVERROR_EOF) {
            return nullptr;
          }
          good(code, "read");
          if (packet->stream_index == m_index) {
            if (packet->pts == AV_NOPTS_VALUE) {
              packet->pts = packet->dts;
            }
            return packet;
          }
          av_packet_unref(packet.get());
        }
      }

    private:
      bool seekTo(double at) {
        const auto stamp = static_cast<std::int64_t>(std::floor((at + start()) / av_q2d(stream().time_base)));
        return av_seek_frame(m_input.get(), m_index, stamp, AVSEEK_FLAG_BACKWARD) >= 0;
      }

      const std::atomic<bool>& m_stop;
      Input m_input;
      int m_index = 0;
    };

    CodecContext decoderOf(const AVStream& stream) {
      const AVCodec* codec = avcodec_find_decoder(stream.codecpar->codec_id);
      if (codec == nullptr) {
        fail(Error::Unreadable, "no decoder");
      }
      CodecContext out(there(avcodec_alloc_context3(codec), "decoder"));
      good(avcodec_parameters_to_context(out.get(), stream.codecpar), "decoder");
      out->pkt_timebase = stream.time_base;
      out->thread_count = 0;
      if (avcodec_open2(out.get(), codec, nullptr) < 0) {
        fail(Error::Unreadable, "decoder");
      }
      return out;
    }

    // Decodes a stream from the last good place before `from`; `take` gets each frame with its time, false ends it.
    void decode(Reader& reader, double from, const std::function<bool(AVFrame&, double)>& take) {
      const CodecContext decoder = decoderOf(reader.stream());
      reader.seek(from);
      const Frame frame = newFrame();
      for (bool ended = false; !ended;) {
        const Packet packet = reader.read();
        ended = packet == nullptr;
        // A damaged packet is a damaged picture, not the end.
        if (const int code = avcodec_send_packet(decoder.get(), packet.get()); code < 0 && code != AVERROR_INVALIDDATA && code != AVERROR_EOF) {
          good(code, "decode");
        }
        for (;;) {
          const int code = avcodec_receive_frame(decoder.get(), frame.get());
          if (code == AVERROR(EAGAIN) || code == AVERROR_EOF) {
            break;
          }
          if (code == AVERROR_INVALIDDATA) {
            continue;
          }
          good(code, "decode");
          const std::int64_t stamp = frame->best_effort_timestamp;
          const bool more = stamp == AV_NOPTS_VALUE || take(*frame, reader.seconds(stamp));
          av_frame_unref(frame.get());
          if (!more) {
            return;
          }
        }
      }
    }

    int quarters(double degrees) { return (static_cast<int>(std::lround(degrees / 90.0)) % 4 + 4) % 4; }

    double rotationOf(const AVCodecParameters& codec) {
      const AVPacketSideData* matrix =
          av_packet_side_data_get(codec.coded_side_data, codec.nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
      if (matrix == nullptr || matrix->size < 9 * sizeof(std::int32_t)) {
        return 0.0;
      }
      const double angle = av_display_rotation_get(reinterpret_cast<const std::int32_t*>(matrix->data));
      return std::isnan(angle) ? 0.0 : angle;
    }

    bool highRange(AVColorTransferCharacteristic transfer) {
      return transfer == AVCOL_TRC_SMPTE2084 || transfer == AVCOL_TRC_ARIB_STD_B67;
    }

    // What the first part's file gives the new one.
    struct Shape {
      int width = 0;
      int height = 0;
      AVPixelFormat format = AV_PIX_FMT_YUV420P;
      AVRational aspect{1, 1};
      AVRational rate{0, 1};
      double rotation = 0.0; // degrees against the clock that a player turns it by
      bool interlaced = false;
      AVColorRange range = AVCOL_RANGE_UNSPECIFIED;
      AVColorPrimaries primaries = AVCOL_PRI_UNSPECIFIED;
      AVColorTransferCharacteristic transfer = AVCOL_TRC_UNSPECIFIED;
      AVColorSpace space = AVCOL_SPC_UNSPECIFIED;
      AVChromaLocation chroma = AVCHROMA_LOC_UNSPECIFIED;
      bool operator==(const Shape& other) const {
        return width == other.width && height == other.height && format == other.format && av_cmp_q(aspect, other.aspect) == 0
            && std::abs(std::remainder(rotation - other.rotation, 360.0)) < 1.0 && range == other.range && primaries == other.primaries
            && transfer == other.transfer && space == other.space && interlaced == other.interlaced;
      }
    };

    Shape shapeOf(const AVStream& stream) {
      const AVCodecParameters& c = *stream.codecpar;
      const AVRational aspect = stream.sample_aspect_ratio.num > 0 ? stream.sample_aspect_ratio : c.sample_aspect_ratio;
      return {.width = c.width, .height = c.height, .format = static_cast<AVPixelFormat>(c.format),
              .aspect = aspect.num > 0 ? aspect : AVRational{1, 1},
              .rate = stream.avg_frame_rate.num > 0 ? stream.avg_frame_rate : stream.r_frame_rate, .rotation = rotationOf(c),
              .interlaced = c.field_order > AV_FIELD_PROGRESSIVE,
              .range = c.color_range, .primaries = c.color_primaries, .transfer = c.color_trc, .space = c.color_space,
              .chroma = c.chroma_location};
    }

    // The same with what a view turns.
    Shape shapeOf(const AVStream& stream, const View& view) {
      Shape shape = shapeOf(stream);
      shape.rotation = std::remainder(shape.rotation - 90.0 * view.turns, 360.0);
      return shape;
    }

    // Brings the pictures of a part into the shape of the first one: cropped, turned, fitted with black around them, in its
    // colours.
    class Fit {
    public:
      // `turned`: what the part's view adds to the turn that its file asks for.
      // `fill`: over all of the shape, for a strip, instead of black around it.
      Fit(const AVFrame& like, const Shape& from, const View& view, const Shape& to, AVRational timeBase, bool fill = false) : m_from(timeBase) {
        m_graph.reset(there(avfilter_graph_alloc(), "filters"));
        const std::string source = std::format(
            "video_size={}x{}:pix_fmt={}:time_base={}/{}:pixel_aspect={}/{}:colorspace={}:range={}", like.width, like.height, like.format,
            timeBase.num, timeBase.den, from.aspect.num, from.aspect.den, static_cast<int>(like.colorspace), static_cast<int>(like.color_range));
        good(avfilter_graph_create_filter(&m_in, avfilter_get_by_name("buffer"), "in", source.c_str(), nullptr, m_graph.get()), "filters");
        good(avfilter_graph_create_filter(&m_out, avfilter_get_by_name("buffersink"), "out", nullptr, nullptr, m_graph.get()), "filters");
        std::string steps;
        if (from.interlaced && !to.interlaced) {
          steps += "bwdif=mode=send_frame:deint=interlaced,"; // lines of two moments can't be turned or moved
          m_lengths = false;
        }
        // The turn of the file alone is what is left without the view's.
        if (const StoredRect rect = storedRect(view, like.width, like.height, -quarters(from.rotation) - view.turns);
            rect.width != like.width || rect.height != like.height) {
          steps += std::format("crop={}:{}:{}:{}:exact=1,", rect.width, rect.height, rect.x, rect.y);
        }
        // The new file says how far to turn its pictures: this part is turned by what is missing to that.
        const int turn = quarters(from.rotation - to.rotation);
        steps += turn == 1 ? "transpose=cclock," : turn == 2 ? "hflip,vflip," : turn == 3 ? "transpose=clock," : "";
        const bool colours = from.primaries != to.primaries || from.transfer != to.transfer || from.space != to.space;
        if (colours && avfilter_get_by_name("zscale") != nullptr && from.primaries != AVCOL_PRI_UNSPECIFIED) {
          const auto name = [](const char* text, const char* fallback) { return text != nullptr && std::string_view(text) != "unknown" ? text : fallback; };
          const std::string target = std::format("p={}:t={}:m={}", name(av_color_primaries_name(to.primaries), "bt709"),
                                                 name(av_color_transfer_name(to.transfer), "bt709"), name(av_color_space_name(to.space), "bt709"));
          if (highRange(from.transfer) && !highRange(to.transfer)) {
            steps += "zscale=t=linear:npl=203,format=gbrpf32le,zscale=p=bt709,tonemap=mobius:desat=0,zscale=" + target + ":r=limited,";
          } else {
            steps += "zscale=" + target + ":npl=203,";
          }
        }
        const std::string rest = fill ? std::format("crop={}:{}", to.width, to.height) : std::format("pad={}:{}:(ow-iw)/2:(oh-ih)/2", to.width, to.height);
        steps += std::format("scale={}:{}:force_original_aspect_ratio={}:flags=lanczos,{},setsar={}/{},format={}", to.width, to.height,
                             fill ? "increase" : "decrease", rest, to.aspect.num, to.aspect.den, av_get_pix_fmt_name(to.format));
        AVFilterInOut* outputs = avfilter_inout_alloc();
        AVFilterInOut* inputs = avfilter_inout_alloc();
        *outputs = {.name = av_strdup("in"), .filter_ctx = m_in, .pad_idx = 0, .next = nullptr};
        *inputs = {.name = av_strdup("out"), .filter_ctx = m_out, .pad_idx = 0, .next = nullptr};
        const int code = avfilter_graph_parse_ptr(m_graph.get(), steps.c_str(), &inputs, &outputs, nullptr);
        avfilter_inout_free(&inputs);
        avfilter_inout_free(&outputs);
        good(code, "filters");
        good(avfilter_graph_config(m_graph.get(), nullptr), "filters");
      }

      // One picture for one.
      Frame operator()(AVFrame& frame) {
        feed(&frame);
        Frame out = next();
        there(out.get(), "filter");
        return out;
      }

      // A step that looks at the pictures around one gives it later: feed() takes null behind the last, next() gives null
      // while there is none. The stamps are the ones that came in.
      void feed(AVFrame* frame) { good(av_buffersrc_add_frame_flags(m_in, frame, AV_BUFFERSRC_FLAG_KEEP_REF), "filter"); }
      Frame next() {
        Frame out = newFrame();
        const int code = av_buffersink_get_frame(m_out, out.get());
        if (code == AVERROR(EAGAIN) || code == AVERROR_EOF) {
          return nullptr;
        }
        good(code, "filter");
        const AVRational base = av_buffersink_get_time_base(m_out);
        out->pts = av_rescale_q(out->pts, base, m_from);
        out->duration = m_lengths ? av_rescale_q(out->duration, base, m_from) : 0;
        return out;
      }

    private:
      AVRational m_from;
      bool m_lengths = true; // the steps keep how long a picture stands
      Graph m_graph;
      AVFilterContext* m_in = nullptr;
      AVFilterContext* m_out = nullptr;
    };

    CodecContext pictureEncoder(AVCodecID codec, const Shape& shape, AVRational timeBase, std::optional<unsigned> number, bool alone, bool global) {
      const AVCodec* encoder = avcodec_find_encoder_by_name(codec == AV_CODEC_ID_HEVC ? "libx265" : "libx264");
      if (encoder == nullptr) {
        fail(Error::NoEncoder, avcodec_get_name(codec));
      }
      CodecContext out(there(avcodec_alloc_context3(encoder), "encoder"));
      out->log_level_offset = kQuieter;
      out->width = shape.width;
      out->height = shape.height;
      out->pix_fmt = shape.format;
      out->sample_aspect_ratio = shape.aspect;
      out->time_base = timeBase;
      out->framerate = shape.rate.num > 0 ? shape.rate : AVRational{30, 1};
      out->color_range = shape.range;
      out->color_primaries = shape.primaries;
      out->color_trc = shape.transfer;
      out->colorspace = shape.space;
      out->chroma_sample_location = shape.chroma;
      out->thread_count = 0;
      if (global) {
        out->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
      }
      AVDictionary* options = nullptr;
      av_dict_set(&options, "crf", kQuality, 0);
      av_dict_set(&options, "forced-idr", "1", 0);
      // Pictures that stand alone gain nothing from the search of a slow preset.
      av_dict_set(&options, "preset", codec != AV_CODEC_ID_HEVC ? "medium" : alone ? "superfast" : "fast", 0);
      if (codec == AV_CODEC_ID_HEVC) {
        std::string more = "log-level=none:open-gop=0:repeat-headers=0:info=0";
        if (alone) {
          more += ":wpp=0:slices=1:bframes=0:scaling-list=off";
        }
        av_dict_set(&options, "x265-params", more.c_str(), 0);
      } else if (number.has_value()) {
        av_dict_set(&options, "x264-params", std::format("sps-id={}", *number).c_str(), 0);
      }
      if (alone) {
        out->max_b_frames = 0;
      }
      if (shape.interlaced) {
        out->flags |= AV_CODEC_FLAG_INTERLACED_DCT | AV_CODEC_FLAG_INTERLACED_ME;
      }
      const int code = avcodec_open2(out.get(), encoder, &options);
      av_dict_free(&options);
      if (code < 0) {
        fail(Error::NoEncoder, avcodec_get_name(codec));
      }
      return out;
    }

    // The pictures of the new file, in the order they are decoded in; gives each its place in the file's order.
    class PictureTrack {
    public:
      PictureTrack(AVFormatContext& output, AVStream& stream, int reorder) : m_output(output), m_stream(stream), m_reorder(reorder) {}

      // `pts` in the track's own time base. `ordered`: one encoder makes all of them, and its packets have their place.
      void write(Packet packet, std::int64_t pts, std::int64_t duration, bool ordered = false) {
        packet->pts = pts;
        packet->duration = duration;
        if (ordered && packet->dts != AV_NOPTS_VALUE) {
          send(std::move(packet));
          return;
        }
        m_shown.push(pts);
        // The n-th packet is decoded when the picture `reorder` places before it in the order of the eye is shown: never
        // after its own picture, and always later than the one before.
        std::int64_t dts = 0;
        if (m_count < m_reorder) {
          dts = pts - (m_reorder - m_count) * std::max<std::int64_t>(1, duration);
          dts = m_count == 0 ? dts : std::min(m_first + m_count * std::max<std::int64_t>(1, duration), m_shown.top());
          m_first = m_count == 0 ? dts : m_first;
        } else {
          dts = m_shown.top();
          m_shown.pop();
        }
        if (m_count > 0 && dts <= m_last) {
          dts = m_last + 1;
        }
        packet->dts = std::min(dts, pts);
        m_last = packet->dts;
        ++m_count;
        send(std::move(packet));
      }
      void setBase(AVRational base) { m_base = base; }

    private:
      void send(Packet packet) {
        packet->stream_index = m_stream.index;
        packet->pos = -1;
        av_packet_rescale_ts(packet.get(), m_base, m_stream.time_base);
        good(av_interleaved_write_frame(&m_output, packet.get()), "write");
      }

      AVFormatContext& m_output;
      AVStream& m_stream;
      int m_reorder;
      AVRational m_base{1, 90000};
      std::priority_queue<std::int64_t, std::vector<std::int64_t>, std::greater<>> m_shown;
      std::int64_t m_first = 0;
      std::int64_t m_last = 0;
      std::int64_t m_count = 0;
    };

    struct Place {
      Part part;
      double begins = 0.0; // in the new file
      [[nodiscard]] double length() const { return part.to - part.from; }
    };

    // One sound of the new file. It is asked for the time that the pictures have reached.
    class SoundTrack {
    public:
      SoundTrack(AVFormatContext& output, const std::vector<Place>& places, std::size_t number, const std::atomic<bool>& stop)
          : m_output(output), m_places(places), m_number(number), m_stop(stop) {
        const AVCodecParameters* like = nullptr;
        AVDictionary* tags = nullptr;
        int disposition = 0;
        std::unique_ptr<Reader> reader;
        for (const Place& place : places) {
          reader = std::make_unique<Reader>(place.part.file, stop);
          if (const auto streams = reader->streams(AVMEDIA_TYPE_AUDIO); number < streams.size()) {
            const AVStream& stream = *reader->input().streams[streams[number]];
            like = stream.codecpar;
            disposition = stream.disposition;
            av_dict_copy(&tags, av_dict_get(stream.metadata, "language", nullptr, 0) != nullptr ? stream.metadata : nullptr, 0);
            break;
          }
        }
        there(like, "sound");
        const bool opus = std::string_view(output.oformat->name) == "webm";
        const AVCodec* encoder = there(avcodec_find_encoder(opus ? AV_CODEC_ID_OPUS : AV_CODEC_ID_AAC), "sound encoder");
        m_encoder.reset(there(avcodec_alloc_context3(encoder), "sound encoder"));
        m_encoder->log_level_offset = kQuieter;
        constexpr int kMostChannels = 8;
        const int channels = std::clamp(like->ch_layout.nb_channels, 1, kMostChannels);
        av_channel_layout_default(&m_encoder->ch_layout, channels == 7 ? 6 : channels);
        // 96 kHz and the like stay below what every device plays.
        constexpr int kHighestRate = 48000;
        m_encoder->sample_rate = like->sample_rate == 44100 || like->sample_rate == 32000 ? like->sample_rate : kHighestRate;
        m_encoder->sample_fmt = AV_SAMPLE_FMT_FLTP;
        constexpr std::int64_t kPerChannel = 112000;
        m_encoder->bit_rate = std::max<std::int64_t>(kPerChannel * m_encoder->ch_layout.nb_channels,
                                                     std::min<std::int64_t>(like->bit_rate, 160000LL * m_encoder->ch_layout.nb_channels));
        m_encoder->time_base = {1, m_encoder->sample_rate};
        if ((output.oformat->flags & AVFMT_GLOBALHEADER) != 0) {
          m_encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }
        good(avcodec_open2(m_encoder.get(), encoder, nullptr), "sound encoder");
        m_stream = there(avformat_new_stream(&output, nullptr), "sound");
        good(avcodec_parameters_from_context(m_stream->codecpar, m_encoder.get()), "sound");
        m_stream->time_base = m_encoder->time_base;
        m_stream->disposition = disposition;
        if (const AVDictionaryEntry* language = av_dict_get(tags, "language", nullptr, 0)) {
          av_dict_set(&m_stream->metadata, "language", language->value, 0);
        }
        av_dict_free(&tags);
        m_waiting.resize(static_cast<std::size_t>(m_encoder->ch_layout.nb_channels));
      }

      void until(double time) {
        while (m_place < m_places.size() && static_cast<double>(m_sent + waiting()) < time * rate()) {
          step();
        }
      }

      void finish() {
        until(std::numeric_limits<double>::infinity());
        encode(true);
        good(avcodec_send_frame(m_encoder.get(), nullptr), "sound encoder");
        drain();
      }

    private:
      [[nodiscard]] double rate() const { return m_encoder->sample_rate; }
      [[nodiscard]] std::int64_t waiting() const { return static_cast<std::int64_t>(m_waiting.front().size()); }

      // Decodes a little more, or goes to the next part.
      void step() {
        const Place& place = m_places[m_place];
        const auto end = static_cast<std::int64_t>(std::llround((place.begins + place.length()) * rate()));
        if (m_reader == nullptr) {
          m_partBegin = m_sent + waiting();
          m_partEnd = end;
          m_reader = std::make_unique<Reader>(place.part.file, m_stop);
          const auto streams = m_reader->streams(AVMEDIA_TYPE_AUDIO);
          if (m_number >= streams.size()) {
            silence(end);
            leave();
            return;
          }
          m_reader->use(streams[m_number]);
          m_decoder = decoderOf(m_reader->stream());
          // A codec's first frames need the ones before them.
          m_reader->seek(std::max(0.0, place.part.from - 0.2));
          m_resampler.reset();
        }
        const Packet packet = m_reader->read();
        if (const int code = avcodec_send_packet(m_decoder.get(), packet.get()); code < 0 && code != AVERROR_INVALIDDATA && code != AVERROR_EOF) {
          good(code, "sound");
        }
        const Frame frame = newFrame();
        for (;;) {
          const int code = avcodec_receive_frame(m_decoder.get(), frame.get());
          if (code == AVERROR(EAGAIN) || code == AVERROR_EOF) {
            break;
          }
          if (code == AVERROR_INVALIDDATA) {
            continue;
          }
          good(code, "sound");
          take(*frame, place);
          av_frame_unref(frame.get());
          if (m_sent + waiting() >= m_partEnd) {
            leave();
            return;
          }
        }
        if (packet == nullptr) {
          silence(m_partEnd);
          leave();
        }
      }

      void take(AVFrame& frame, const Place& place) {
        if (m_resampler == nullptr) {
          SwrContext* context = nullptr;
          good(swr_alloc_set_opts2(&context, &m_encoder->ch_layout, AV_SAMPLE_FMT_FLTP, m_encoder->sample_rate, &frame.ch_layout,
                                   static_cast<AVSampleFormat>(frame.format), frame.sample_rate, 0, nullptr), "sound");
          m_resampler.reset(context);
          good(swr_init(context), "sound");
        }
        const int room = good(swr_get_out_samples(m_resampler.get(), frame.nb_samples), "sound");
        const std::size_t channels = m_waiting.size();
        std::vector<std::vector<float>> samples(channels, std::vector<float>(static_cast<std::size_t>(room)));
        std::vector<std::uint8_t*> planes;
        for (auto& channel : samples) {
          planes.push_back(reinterpret_cast<std::uint8_t*>(channel.data()));
        }
        const std::int64_t held = swr_get_delay(m_resampler.get(), m_encoder->sample_rate);
        const int got = good(swr_convert(m_resampler.get(), planes.data(), room, const_cast<const std::uint8_t**>(frame.extended_data),
                                         frame.nb_samples), "sound");
        const double at = m_reader->seconds(frame.best_effort_timestamp != AV_NOPTS_VALUE ? frame.best_effort_timestamp : 0);
        // Where the first of these samples stands in the new file.
        std::int64_t begin = static_cast<std::int64_t>(std::llround((place.begins + at - place.part.from) * rate())) - held;
        const std::int64_t next = m_sent + waiting();
        // Rounding of the time stamps is no gap.
        if (std::abs(begin - next) <= static_cast<std::int64_t>(rate() * 0.005) && next > m_partBegin) {
          begin = next;
        }
        if (begin > next) {
          silence(std::min(begin, m_partEnd));
        }
        const std::int64_t from = std::max<std::int64_t>(0, m_sent + waiting() - begin);
        const std::int64_t to = std::min<std::int64_t>(got, m_partEnd - begin);
        if (from >= to) {
          return;
        }
        fade(samples, begin, from, to);
        for (std::size_t c = 0; c < channels; ++c) {
          m_waiting[c].insert(m_waiting[c].end(), samples[c].begin() + from, samples[c].begin() + to);
        }
        encode(false);
      }

      void fade(std::vector<std::vector<float>>& samples, std::int64_t begin, std::int64_t from, std::int64_t to) const {
        const auto length = static_cast<std::int64_t>(kFade * rate());
        for (std::int64_t i = from; i < to; ++i) {
          const std::int64_t edge = std::min(begin + i - m_partBegin, m_partEnd - 1 - (begin + i));
          if (edge >= length) {
            i = std::max(i, m_partEnd - length - begin - 1);
            continue;
          }
          const float gain = static_cast<float>(edge + 1) / static_cast<float>(length + 1);
          for (auto& channel : samples) {
            channel[static_cast<std::size_t>(i)] *= gain;
          }
        }
      }

      void silence(std::int64_t to) {
        const std::int64_t count = to - m_sent - waiting();
        for (auto& channel : m_waiting) {
          channel.insert(channel.end(), static_cast<std::size_t>(std::max<std::int64_t>(0, count)), 0.0F);
        }
        encode(false);
      }

      void leave() {
        ++m_place;
        m_reader.reset();
        m_decoder.reset();
        m_resampler.reset();
      }

      void encode(bool all) {
        const auto size = static_cast<std::size_t>(m_encoder->frame_size > 0 ? m_encoder->frame_size : 1024);
        while (m_waiting.front().size() >= size || (all && !m_waiting.front().empty())) {
          const std::size_t count = std::min(size, m_waiting.front().size());
          const Frame frame = newFrame();
          frame->nb_samples = static_cast<int>(count);
          frame->format = m_encoder->sample_fmt;
          frame->sample_rate = m_encoder->sample_rate;
          good(av_channel_layout_copy(&frame->ch_layout, &m_encoder->ch_layout), "sound");
          good(av_frame_get_buffer(frame.get(), 0), "sound");
          for (std::size_t c = 0; c < m_waiting.size(); ++c) {
            std::copy_n(m_waiting[c].begin(), count, reinterpret_cast<float*>(frame->extended_data[c]));
            m_waiting[c].erase(m_waiting[c].begin(), m_waiting[c].begin() + static_cast<std::ptrdiff_t>(count));
          }
          frame->pts = m_sent;
          m_sent += static_cast<std::int64_t>(count);
          good(avcodec_send_frame(m_encoder.get(), frame.get()), "sound encoder");
          drain();
        }
      }

      void drain() {
        for (;;) {
          const Packet packet = newPacket();
          const int code = avcodec_receive_packet(m_encoder.get(), packet.get());
          if (code == AVERROR(EAGAIN) || code == AVERROR_EOF) {
            return;
          }
          good(code, "sound encoder");
          packet->stream_index = m_stream->index;
          av_packet_rescale_ts(packet.get(), m_encoder->time_base, m_stream->time_base);
          good(av_interleaved_write_frame(&m_output, packet.get()), "write");
        }
      }

      AVFormatContext& m_output;
      const std::vector<Place>& m_places;
      std::size_t m_number;
      const std::atomic<bool>& m_stop;
      AVStream* m_stream = nullptr;
      CodecContext m_encoder;
      std::size_t m_place = 0;
      std::int64_t m_partBegin = 0; // samples of the new file
      std::int64_t m_partEnd = 0;
      std::unique_ptr<Reader> m_reader;
      CodecContext m_decoder;
      Resampler m_resampler;
      std::vector<std::deque<float>> m_waiting; // by channel
      std::int64_t m_sent = 0;
    };

    // Subtitles that are text or pictures of their own: copied, moved, and cut off where their part ends.
    class SubtitleTrack {
    public:
      SubtitleTrack(AVFormatContext& output, const std::vector<Place>& places, int index, const std::atomic<bool>& stop)
          : m_output(output), m_places(places), m_index(index), m_stop(stop) {
        const Reader reader(places.front().part.file, stop);
        const AVStream& from = *reader.input().streams[index];
        m_stream = there(avformat_new_stream(&output, nullptr), "subtitles");
        good(avcodec_parameters_copy(m_stream->codecpar, from.codecpar), "subtitles");
        m_stream->codecpar->codec_tag = 0;
        m_stream->time_base = {1, 1000};
        m_stream->disposition = from.disposition;
        av_dict_copy(&m_stream->metadata, from.metadata, 0);
      }

      void until(double time) {
        while (m_place < m_places.size() && m_reached < time) {
          const Place& place = m_places[m_place];
          if (m_reader == nullptr) {
            m_reader = std::make_unique<Reader>(place.part.file, m_stop);
            m_reader->use(m_index);
            constexpr double kLongestLine = 10.0; // one that began before the part and still stands
            m_reader->seek(std::max(0.0, place.part.from - kLongestLine));
          }
          Packet packet = m_reader->read();
          const double at = packet != nullptr ? m_reader->seconds(packet->pts) : place.part.to;
          if (packet == nullptr || at >= place.part.to) {
            m_reached = place.begins + place.length();
            m_reader.reset();
            ++m_place;
            continue;
          }
          const double base = av_q2d(m_reader->stream().time_base);
          const double from = std::max(at, place.part.from);
          const double to = std::min(at + static_cast<double>(packet->duration) * base, place.part.to);
          m_reached = std::max(m_reached, place.begins + from - place.part.from);
          if (to <= from) {
            continue;
          }
          const double unit = av_q2d(m_stream->time_base);
          packet->pts = packet->dts = static_cast<std::int64_t>(std::llround((place.begins + from - place.part.from) / unit));
          packet->duration = static_cast<std::int64_t>(std::llround((to - from) / unit));
          packet->stream_index = m_stream->index;
          packet->pos = -1;
          good(av_interleaved_write_frame(&m_output, packet.get()), "write");
        }
      }

    private:
      AVFormatContext& m_output;
      const std::vector<Place>& m_places;
      int m_index;
      const std::atomic<bool>& m_stop;
      AVStream* m_stream = nullptr;
      std::size_t m_place = 0;
      double m_reached = 0.0;
      std::unique_ptr<Reader> m_reader;
    };

    std::optional<nal::Codec> unitsOf(AVCodecID codec) {
      return codec == AV_CODEC_ID_H264   ? std::optional(nal::Codec::H264)
          : codec == AV_CODEC_ID_HEVC ? std::optional(nal::Codec::Hevc)
                                      : std::nullopt;
    }

    // Makes the new file.
    class Writer {
    public:
      Writer(const std::vector<Part>& parts, const fs::path& to, const std::function<void(double)>& progress, const std::atomic<bool>& stop,
             bool keep)
          : m_progress(progress), m_stop(stop) {
        for (const Part& part : parts) {
          m_places.push_back({.part = part, .begins = m_length});
          m_length += part.to - part.from;
        }
        openFirst();
        AVFormatContext* output = nullptr;
        good(avformat_alloc_output_context2(&output, nullptr, nullptr, to.c_str()), "output");
        m_output.reset(output);
        choosePicture();
        chooseCodec(keep && !m_upright);
        openTracks();
        if ((output->oformat->flags & AVFMT_NOFILE) == 0) {
          good(avio_open(&output->pb, to.c_str(), AVIO_FLAG_WRITE), "output");
        }
        AVDictionary* options = nullptr;
        av_dict_set(&options, "movflags", "+faststart+use_metadata_tags", 0); // it begins at once when it is sent to somebody
        const int code = avformat_write_header(output, &options);
        av_dict_free(&options);
        good(code, "header");
      }

      Result run() {
        for (const Place& place : m_places) {
          picturesOf(place);
        }
        flush();
        for (auto& sound : m_sounds) {
          sound->finish();
        }
        for (auto& subtitles : m_subtitles) {
          subtitles->until(std::numeric_limits<double>::infinity());
        }
        good(av_write_trailer(m_output.get()), "trailer");
        good(avio_closep(&m_output->pb), "write");
        return {.error = Error::None, .detail = {}, .copied = m_copied, .made = m_made};
      }

      // Where a copied picture stands next to one that was made, in seconds of the new file, and when each picture is shown.
      [[nodiscard]] const std::vector<double>& joins() const { return m_joins; }
      [[nodiscard]] std::vector<double> times() const {
        std::vector<double> out = m_times;
        std::ranges::sort(out);
        return out;
      }

      // Whether a part of the picture is copied as it is.
      [[nodiscard]] bool keeps() const { return m_keep; }

    private:
      void openFirst() {
        m_first = std::make_unique<Reader>(m_places.front().part.file, m_stop);
        const auto pictures = m_first->streams(AVMEDIA_TYPE_VIDEO);
        if (pictures.empty()) {
          fail(Error::Unreadable, "no picture");
        }
        m_first->use(pictures.front());
        m_shape = shapeOf(m_first->stream(), m_places.front().part.view);
        if (m_shape.width <= 0 || m_shape.format == AV_PIX_FMT_NONE) {
          fail(Error::Unreadable, "no size");
        }
      }

      // A turn alone needs no new pictures: the file says how far to turn them. Matroska can say it too, but few players
      // listen. A cropped picture is made as it is seen.
      void choosePicture() {
        const View& view = m_places.front().part.view;
        m_upright = !view.whole() || (view.turns != 0 && !isMp4());
        if (!m_upright) {
          return;
        }
        const StoredRect rect = storedRect(view, m_shape.width, m_shape.height, -quarters(m_shape.rotation) - view.turns);
        m_shape.width = rect.width;
        m_shape.height = rect.height;
        if (quarters(m_shape.rotation) % 2 != 0) {
          std::swap(m_shape.width, m_shape.height);
          std::swap(m_shape.aspect.num, m_shape.aspect.den);
        }
        m_shape.rotation = 0.0;
        m_shape.interlaced = false;
      }

      void chooseCodec(bool keep) {
        const AVCodecParameters& from = *m_first->stream().codecpar;
        const auto units = unitsOf(from.codec_id);
        m_codec = from.codec_id == AV_CODEC_ID_HEVC ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
        if (!keep || !units.has_value()) {
          m_shape.width = std::max(2, m_shape.width / 2 * 2);
          m_shape.height = std::max(2, m_shape.height / 2 * 2);
          if (m_codec == AV_CODEC_ID_H264) {
            // What every device shows.
            const AVPixFmtDescriptor* format = av_pix_fmt_desc_get(m_shape.format);
            if (format != nullptr && format->comp[0].depth > 8) {
              m_codec = AV_CODEC_ID_HEVC;
              m_shape.format = AV_PIX_FMT_YUV420P10;
            } else {
              m_shape.format = AV_PIX_FMT_YUV420P;
            }
          }
          return;
        }
        m_units = *units;
        const auto configuration = nal::configuration(m_units, {from.extradata, static_cast<std::size_t>(from.extradata_size)});
        if (!configuration.has_value() || configuration->sets.empty()) {
          return;
        }
        m_sets = configuration->sets;
        std::vector<bool> taken(m_units == nal::Codec::H264 ? 32 : 16);
        for (const nal::Bytes& set : m_sets) {
          if (nal::type(m_units, set) == (m_units == nal::Codec::H264 ? 7 : 33)) {
            const auto number = nal::spsNumber(m_units, set);
            if (!number.has_value() || *number >= taken.size()) {
              return;
            }
            taken[*number] = true;
          }
        }
        // Behind the ones of the file, among those that PPS can have too.
        const auto free = std::ranges::find(taken, false, [](bool one) { return one; });
        if (free == taken.end()) {
          return;
        }
        m_number = static_cast<unsigned>(free - taken.begin());
        m_keep = true;
      }

      [[nodiscard]] CodecContext encoder() const {
        return pictureEncoder(m_codec, m_shape, m_base, m_keep && m_units == nal::Codec::H264 ? std::optional(m_number) : std::nullopt,
                              m_keep, true);
      }

      void openTracks() {
        const AVStream& from = m_first->stream();
        // Fine enough for the stamps of the file, whatever they count.
        m_base = from.time_base.num == 1 && from.time_base.den >= 10000 ? from.time_base : AVRational{from.time_base.num, from.time_base.den * 100};
        if (m_base.den <= 0 || m_base.den > 10'000'000) {
          m_base = {1, 90000};
        }
        AVStream* stream = there(avformat_new_stream(m_output.get(), nullptr), "picture");
        const CodecContext made = encoder();
        const nal::View extradata{made->extradata, static_cast<std::size_t>(made->extradata_size)};
        int reorder = made->has_b_frames;
        if (m_keep) {
          good(avcodec_parameters_copy(stream->codecpar, from.codecpar), "picture");
          reorder = std::max(reorder, std::max(from.codecpar->video_delay, 0));
          // Both files' parameter sets, side by side.
          nal::Bytes sets;
          for (const nal::Bytes& set : m_sets) {
            nal::append(sets, set);
          }
          m_renumber.emplace(m_number);
          for (const nal::View set : nal::split(extradata, 0)) {
            if (!nal::isParameterSet(m_units, set)) {
              continue;
            }
            if (m_units == nal::Codec::Hevc) {
              const auto numbered = m_renumber->set(set);
              if (!numbered.has_value()) {
                fail(Error::Failed, "parameter sets");
              }
              nal::append(sets, *numbered);
            } else {
              nal::append(sets, set);
            }
          }
          setExtradata(*stream->codecpar, sets);
        } else {
          good(avcodec_parameters_from_context(stream->codecpar, made.get()), "picture");
          copySideData(*from.codecpar, *stream->codecpar);
        }
        if (m_upright || m_places.front().part.view.turns != 0) {
          noteTurn(*stream->codecpar);
        }
        // What Dolby Vision adds is not made again for new pictures: without its note every player shows the plain HDR below it.
        av_packet_side_data_remove(stream->codecpar->coded_side_data, &stream->codecpar->nb_coded_side_data, AV_PKT_DATA_DOVI_CONF);
        stream->codecpar->codec_tag = m_codec == AV_CODEC_ID_HEVC && isMp4() ? MKTAG('h', 'v', 'c', '1') : 0;
        stream->time_base = m_base;
        stream->avg_frame_rate = from.avg_frame_rate;
        stream->r_frame_rate = from.r_frame_rate;
        stream->sample_aspect_ratio = m_shape.aspect;
        stream->disposition = AV_DISPOSITION_DEFAULT;
        m_pictures = std::make_unique<PictureTrack>(*m_output, *stream, reorder);
        m_pictures->setBase(m_base);

        const bool one = std::ranges::all_of(m_places, [&](const Place& place) { return place.part.file == m_places.front().part.file; });
        std::size_t sounds = m_first->streams(AVMEDIA_TYPE_AUDIO).size();
        if (!one) {
          sounds = 0;
          for (const Place& place : m_places) {
            sounds = std::max<std::size_t>(sounds, Reader(place.part.file, m_stop).streams(AVMEDIA_TYPE_AUDIO).empty() ? 0 : 1);
          }
        }
        for (std::size_t i = 0; i < sounds; ++i) {
          m_sounds.push_back(std::make_unique<SoundTrack>(*m_output, m_places, i, m_stop));
        }
        if (one) {
          for (const int index : m_first->streams(AVMEDIA_TYPE_SUBTITLE)) {
            const AVCodecID codec = m_first->input().streams[index]->codecpar->codec_id;
            if (avformat_query_codec(m_output->oformat, codec, FF_COMPLIANCE_NORMAL) == 1) {
              m_subtitles.push_back(std::make_unique<SubtitleTrack>(*m_output, m_places, index, m_stop));
            }
          }
        }
        for (const char* tag : {"creation_time", "title", "location", "location-eng", "com.apple.quicktime.creationdate",
                                "com.apple.quicktime.location.ISO6709", "com.apple.quicktime.make", "com.apple.quicktime.model"}) {
          if (const AVDictionaryEntry* entry = av_dict_get(m_first->input().metadata, tag, nullptr, 0)) {
            av_dict_set(&m_output->metadata, tag, entry->value, 0);
          }
        }
      }

      [[nodiscard]] bool isMp4() const {
        const std::string_view name = m_output->oformat->name;
        return name == "mp4" || name == "mov" || name == "ipod";
      }

      static void setExtradata(AVCodecParameters& codec, const nal::Bytes& bytes) {
        av_freep(&codec.extradata);
        codec.extradata = static_cast<std::uint8_t*>(there(av_mallocz(bytes.size() + AV_INPUT_BUFFER_PADDING_SIZE), "picture"));
        std::ranges::copy(bytes, codec.extradata);
        codec.extradata_size = static_cast<int>(bytes.size());
      }

      // How it is turned, and what its light means.
      static void copySideData(const AVCodecParameters& from, AVCodecParameters& to) {
        for (int i = 0; i < from.nb_coded_side_data; ++i) {
          const AVPacketSideData& data = from.coded_side_data[i];
          if (data.type != AV_PKT_DATA_DISPLAYMATRIX && data.type != AV_PKT_DATA_MASTERING_DISPLAY_METADATA
              && data.type != AV_PKT_DATA_CONTENT_LIGHT_LEVEL) {
            continue;
          }
          if (AVPacketSideData* copy = av_packet_side_data_new(&to.coded_side_data, &to.nb_coded_side_data, data.type, data.size, 0)) {
            std::copy_n(data.data, data.size, copy->data);
          }
        }
      }

      // How far a player turns the pictures, in place of what the first file said.
      void noteTurn(AVCodecParameters& codec) const {
        av_packet_side_data_remove(codec.coded_side_data, &codec.nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
        const int turns = quarters(-m_shape.rotation);
        if (turns == 0) {
          return;
        }
        AVPacketSideData* note = there(av_packet_side_data_new(&codec.coded_side_data, &codec.nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX,
                                                               9 * sizeof(std::int32_t), 0), "turn");
        auto* matrix = reinterpret_cast<std::int32_t*>(note->data);
        av_display_rotation_set(matrix, -m_shape.rotation);
        // Back to where it was before the turn: QuickTime shows what lies right of and below its corner.
        const auto seen = static_cast<std::int32_t>(av_rescale(m_shape.width, m_shape.aspect.num, m_shape.aspect.den));
        matrix[6] = (turns == 1 ? m_shape.height : turns == 2 ? seen : 0) * 65536;
        matrix[7] = (turns == 2 ? m_shape.height : turns == 3 ? seen : 0) * 65536;
      }

      struct Unit {
        Packet packet;
        bool anew = false; // a decoder can begin here
      };
      using Group = std::vector<Unit>; // from one such place to the next

      // The packet with its units after start codes, without parameter sets; nullopt when it brings sets of its own that the
      // file's head does not have.
      std::optional<Unit> readyToCopy(const AVPacket& packet, int lengthSize) const {
        nal::Bytes bytes;
        bytes.reserve(static_cast<std::size_t>(packet.size) + 64);
        bool anew = false;
        for (const nal::View unit : nal::split(view(packet), lengthSize)) {
          if (nal::isParameterSet(m_units, unit)) {
            if (std::ranges::none_of(m_sets, [&](const nal::Bytes& set) { return std::ranges::equal(set, unit); })) {
              return std::nullopt;
            }
            continue;
          }
          anew = anew || nal::startsAnew(m_units, unit);
          nal::append(bytes, unit);
        }
        Packet out = newPacket();
        good(av_new_packet(out.get(), static_cast<int>(bytes.size())), "packet");
        std::ranges::copy(bytes, out->data);
        out->pts = packet.pts;
        out->duration = packet.duration;
        out->flags = packet.flags;
        return Unit{.packet = std::move(out), .anew = anew};
      }

      // True when the stream of this part can stand beside the first one's.
      [[nodiscard]] bool same(const Reader& reader, const View& view, int& lengthSize) const {
        const AVCodecParameters& codec = *reader.stream().codecpar;
        if (!m_keep || unitsOf(codec.codec_id) != m_units || !view.whole() || !(shapeOf(reader.stream(), view) == m_shape)) {
          return false;
        }
        const auto configuration = nal::configuration(m_units, {codec.extradata, static_cast<std::size_t>(codec.extradata_size)});
        if (!configuration.has_value() || configuration->sets != m_sets) {
          return false;
        }
        lengthSize = configuration->lengthSize;
        return true;
      }

      void picturesOf(const Place& place) {
        Reader reader(place.part.file, m_stop);
        const auto pictures = reader.streams(AVMEDIA_TYPE_VIDEO);
        if (pictures.empty()) {
          fail(Error::Unreadable, "no picture");
        }
        reader.use(pictures.front());
        const double half = 0.5 / std::max(1.0, av_q2d(m_shape.rate.num > 0 ? m_shape.rate : AVRational{30, 1}));
        // The time of a picture is a rounded number: a cut stands between two pictures, not on one.
        const double from = place.part.from - std::min(half, 0.002);
        const double to = place.part.to - std::min(half, 0.002);
        m_partBegins = true;
        int lengthSize = 0;
        if (!same(reader, place.part.view, lengthSize)) {
          make(place, from, to);
          return;
        }
        reader.seek(from);
        double made = from; // all before this is written
        Group group;
        bool copying = false;
        const auto first = [&](const Group& units) {
          double out = std::numeric_limits<double>::infinity();
          for (const Unit& unit : units) {
            out = std::min(out, reader.seconds(unit.packet->pts));
          }
          return out;
        };
        const auto last = [&](const Group& units) {
          double out = -std::numeric_limits<double>::infinity();
          for (const Unit& unit : units) {
            out = std::max(out, reader.seconds(unit.packet->pts));
          }
          return out;
        };
        // A whole group inside the part is copied; else false, and the rest of the part is made again.
        const auto settle = [&] {
          if (group.empty() || !group.front().anew) {
            return true; // before the first place to begin at
          }
          const double begins = reader.seconds(group.front().packet->pts);
          if (begins < from) {
            return true; // still before the cut
          }
          if (last(group) >= to) {
            return false;
          }
          if (!copying) {
            make(place, made, begins); // up to here, and with it the pictures that are shown before the first copied one
            copying = true;
            std::erase_if(group, [&](const Unit& unit) { return reader.seconds(unit.packet->pts) < begins; });
          }
          for (Unit& unit : group) {
            const double at = reader.seconds(unit.packet->pts);
            const double length = static_cast<double>(unit.packet->duration) * av_q2d(reader.stream().time_base);
            m_copied += length;
            made = std::max(made, at + std::min(length, half));
            put(std::move(unit.packet), place, at, length);
          }
          return true;
        };
        bool whole = false;
        for (;;) {
          const Packet packet = reader.read();
          if (packet == nullptr) {
            whole = settle();
            break;
          }
          std::optional<Unit> unit = readyToCopy(*packet, lengthSize);
          if (!unit.has_value()) {
            break;
          }
          if (unit->anew) {
            if (!settle()) {
              break;
            }
            group.clear();
            if (reader.seconds(packet->pts) >= to) {
              // Pictures shown before this one may follow it.
              group.push_back(std::move(*unit));
              for (Packet more = reader.read(); more != nullptr && reader.seconds(more->pts) < reader.seconds(packet->pts); more = reader.read()) {
                group.push_back({.packet = std::move(more)});
              }
              whole = first(group) >= to;
              break;
            }
          }
          group.push_back(std::move(*unit));
        }
        // Before the first copied picture nothing is written yet.
        if ((!whole || !copying) && made < to) {
          make(place, copying && !group.empty() ? std::max(made, std::min(first(group) - half, to)) : made, to);
        }
      }

      // When the picture shown at `at` of the part's file is shown in the new one; the part's first stands from the cut on.
      double timeOf(const Place& place, double at) {
        return std::exchange(m_partBegins, false) ? place.begins : place.begins + std::max(0.0, at - place.part.from);
      }

      void put(Packet packet, const Place& place, double at, double length) {
        const double time = timeOf(place, at);
        const auto stamp = static_cast<std::int64_t>(std::llround(time / av_q2d(m_base)));
        m_pictures->write(std::move(packet), stamp, static_cast<std::int64_t>(std::llround(length / av_q2d(m_base))));
        written(time, true);
        reached(time);
      }

      void written(double time, bool copied) {
        if (m_keep && m_lastCopied.has_value() && *m_lastCopied != copied) {
          m_joins.push_back(time);
        }
        m_lastCopied = copied;
        m_times.push_back(time);
      }

      void reached(double time) {
        for (auto& sound : m_sounds) {
          sound->until(time);
        }
        for (auto& subtitles : m_subtitles) {
          subtitles->until(time);
        }
        // Pictures are written in the order of decoding.
        if (time > m_furthest && m_progress) {
          m_furthest = time;
          m_progress(std::clamp(time / std::max(m_length, 0.001), 0.0, 1.0));
        }
      }

      // Makes the pictures from `from` up to `to` again. When nothing is copied, one encoder goes on through all parts.
      void make(const Place& place, double from, double to) {
        if (to <= from) {
          return;
        }
        // Pictures that each stand alone take much room: a long stretch is better made in one with all the rest.
        if (m_keep && m_units == nal::Codec::Hevc && to - from > kMostAlone) {
          fail(Error::Failed, "few places to cut at");
        }
        if (m_encoder == nullptr) {
          m_encoder = encoder();
        }
        Reader reader(place.part.file, m_stop);
        reader.use(reader.streams(AVMEDIA_TYPE_VIDEO).front());
        const View& view = place.part.view;
        const Shape shape = shapeOf(reader.stream(), view);
        std::unique_ptr<Fit> fit;
        bool first = true;
        double before = -1.0;
        const auto encode = [&](AVFrame& picture, double at) {
          const double time = timeOf(place, at);
          const double length = picture.duration > 0 ? static_cast<double>(picture.duration) * av_q2d(reader.stream().time_base)
              : before >= 0.0                       ? at - before
                                                    : 1.0 / 30.0;
          before = at;
          m_made += length;
          picture.pts = static_cast<std::int64_t>(std::llround(time / av_q2d(m_base)));
          picture.duration = static_cast<std::int64_t>(std::llround(length / av_q2d(m_base)));
          // HEVC pieces among copied ones: each picture alone, so that it can be given its parameter sets.
          const bool alone = m_keep && m_units == nal::Codec::Hevc;
          picture.pict_type = first || alone ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
          picture.flags &= ~AV_FRAME_FLAG_KEY;
          first = false;
          // What the old stream said of this picture is not true of the new one.
          av_frame_remove_side_data(&picture, AV_FRAME_DATA_DOVI_RPU_BUFFER);
          av_frame_remove_side_data(&picture, AV_FRAME_DATA_DOVI_METADATA);
          av_frame_remove_side_data(&picture, AV_FRAME_DATA_A53_CC);
          good(avcodec_send_frame(m_encoder.get(), &picture), "encoder");
          drain();
        };
        const auto fitted = [&] {
          for (Frame picture = fit->next(); picture != nullptr; picture = fit->next()) {
            encode(*picture, reader.seconds(picture->pts));
          }
        };
        decode(reader, from, [&](AVFrame& frame, double at) {
          if (at >= to) {
            return false;
          }
          if (at < from) {
            return true;
          }
          Shape own = shape;
          own.width = frame.width;
          own.height = frame.height;
          own.format = static_cast<AVPixelFormat>(frame.format);
          if (view.whole() && own == m_shape) {
            encode(frame, at);
            return true;
          }
          if (fit == nullptr) {
            fit = std::make_unique<Fit>(frame, own, view, m_shape, reader.stream().time_base);
          }
          frame.pts = frame.best_effort_timestamp;
          fit->feed(&frame);
          fitted();
          return true;
        });
        if (fit != nullptr) {
          fit->feed(nullptr);
          fitted();
        }
        if (m_keep) {
          flush();
        }
      }

      void flush() {
        if (m_encoder != nullptr) {
          good(avcodec_send_frame(m_encoder.get(), nullptr), "encoder");
          drain();
          if (m_held != nullptr) {
            send(true);
          }
          m_encoder.reset();
        }
      }

      void drain() {
        for (;;) {
          Packet packet = newPacket();
          const int code = avcodec_receive_packet(m_encoder.get(), packet.get());
          if (code == AVERROR(EAGAIN) || code == AVERROR_EOF) {
            return;
          }
          good(code, "encoder");
          if (m_held != nullptr) {
            send(false);
          }
          m_held = std::move(packet);
        }
      }

      // The packet before the newest: the last of a piece says that the stream ends there.
      void send(bool last) {
        Packet packet = std::move(m_held);
        const std::int64_t pts = packet->pts;
        const std::int64_t duration = packet->duration;
        if (m_keep) {
          nal::Bytes bytes;
          for (const nal::View unit : nal::split(view(*packet), 0)) {
            if (nal::isParameterSet(m_units, unit)) {
              continue; // in the head of the file
            }
            if (m_units == nal::Codec::Hevc && nal::isPicture(m_units, unit)) {
              const auto numbered = m_renumber->picture(unit);
              if (!numbered.has_value()) {
                fail(Error::Failed, "picture head");
              }
              nal::append(bytes, *numbered);
            } else {
              nal::append(bytes, unit);
            }
          }
          if (last) {
            nal::append(bytes, nal::endOfSequence(m_units));
          }
          Packet out = newPacket();
          good(av_new_packet(out.get(), static_cast<int>(bytes.size())), "packet");
          std::ranges::copy(bytes, out->data);
          out->flags = packet->flags;
          packet = std::move(out);
        }
        m_pictures->write(std::move(packet), pts, duration, !m_keep);
        const double time = static_cast<double>(pts) * av_q2d(m_base);
        written(time, false);
        reached(time);
      }

      const std::function<void(double)>& m_progress;
      double m_furthest = 0.0;
      const std::atomic<bool>& m_stop;
      std::vector<Place> m_places;
      double m_length = 0.0;
      std::unique_ptr<Reader> m_first;
      Shape m_shape;
      Output m_output;
      AVCodecID m_codec = AV_CODEC_ID_H264;
      nal::Codec m_units = nal::Codec::H264;
      bool m_keep = false;
      bool m_upright = false; // the pictures are made as they are seen, with no turn left to the player
      std::vector<nal::Bytes> m_sets;
      unsigned m_number = 0;
      std::optional<nal::HevcRenumber> m_renumber;
      AVRational m_base{1, 90000};
      std::unique_ptr<PictureTrack> m_pictures;
      std::vector<std::unique_ptr<SoundTrack>> m_sounds;
      std::vector<std::unique_ptr<SubtitleTrack>> m_subtitles;
      bool m_partBegins = false; // the next picture is the first of its part
      CodecContext m_encoder;
      Packet m_held;
      std::optional<bool> m_lastCopied;
      std::vector<double> m_joins;
      std::vector<double> m_times;
      double m_copied = 0.0;
      double m_made = 0.0;
    };
    // Decodes the new file around its joins: every picture has to be there, whole and at its time.
    bool plays(const fs::path& file, const std::vector<double>& joins, const std::vector<double>& times, const std::atomic<bool>& stop) {
      constexpr double kAround = 0.4;
      constexpr double kExact = 0.0015; // Matroska counts in milliseconds
      Reader reader(file, stop);
      reader.use(reader.streams(AVMEDIA_TYPE_VIDEO).front());
      double checked = -1.0;
      for (const double join : joins) {
        const double from = std::max(checked, join - kAround);
        const double to = join + kAround;
        if (to <= from) {
          continue;
        }
        checked = to;
        auto next = std::ranges::lower_bound(times, from - kExact);
        const auto end = std::ranges::lower_bound(times, to - kExact);
        bool good = true;
        decode(reader, from, [&](AVFrame& frame, double at) {
          if (at < from - kExact) {
            return true;
          }
          if (next == end) {
            return false;
          }
          good = good && std::abs(at - *next) <= kExact && frame.decode_error_flags == 0 && (frame.flags & AV_FRAME_FLAG_CORRUPT) == 0;
          ++next;
          return good;
        });
        if (!good || next != end) {
          return false;
        }
      }
      return true;
    }
  } // namespace

  std::string extensionFor(const fs::path& first) {
    std::string extension = first.extension().string();
    std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension == ".mkv" || extension == ".mov" || extension == ".m4v" ? extension : ".mp4";
  }

  Result write(const std::vector<Part>& parts, const fs::path& to, const std::function<void(double)>& progress, const std::atomic<bool>& stop) {
    if (parts.empty()) {
      return {.error = Error::Failed, .detail = "no parts"};
    }
    const fs::path growing = to.parent_path() / ("." + to.stem().string() + ".part" + to.extension().string());
    std::error_code ignored;
    Result result;
    for (const bool keep : {true, false}) {
      try {
        Writer writer(parts, growing, progress, stop, keep);
        result = writer.run();
        if (!writer.joins().empty() && !plays(growing, writer.joins(), writer.times(), stop)) {
          fail(Error::Failed, "a join does not play");
        }
      } catch (const Failure& failure) {
        result = {.error = failure.error, .detail = failure.detail};
        fs::remove(growing, ignored);
        if (keep && failure.error == Error::Failed) {
          kLog.warn("copying the pictures failed ({}); all are made again", failure.detail);
          continue;
        }
        return result;
      }
      break;
    }
    // On the disk before the copy is called saved.
    if (!andromeda::syncPublishedPath(growing)) {
      fs::remove(growing, ignored);
      return {.error = Error::Failed, .detail = "the disk did not take the copy"};
    }
    if (std::error_code ec; fs::rename(growing, to, ec), ec) {
      fs::remove(growing, ignored);
      return {.error = Error::Failed, .detail = ec.message()};
    }
    if (!andromeda::syncPublishedPath(to.parent_path())) {
      fs::remove(to, ignored);
      return {.error = Error::Failed, .detail = "the disk did not take the copy's name"};
    }
    return result;
  }

  namespace {
    // The times of the pictures from `at - around` to `at + around`, in the order they are shown.
    std::vector<double> timesAround(const fs::path& file, double at, double around) {
      const std::atomic<bool> stop{false};
      Reader reader(file, stop);
      const auto pictures = reader.streams(AVMEDIA_TYPE_VIDEO);
      std::vector<double> times;
      if (pictures.empty()) {
        return times;
      }
      reader.use(pictures.front());
      reader.seek(std::max(0.0, at - around));
      constexpr double kPast = 1.0; // packets are not in the order of their times
      for (Packet packet = reader.read(); packet != nullptr; packet = reader.read()) {
        const double time = reader.seconds(packet->pts);
        if (time >= at - around && time <= at + around) {
          times.push_back(std::max(0.0, time));
        } else if (time > at + around + kPast) {
          break;
        }
      }
      std::ranges::sort(times);
      return times;
    }
  } // namespace

  double nearestPicture(const fs::path& file, double at) {
    try {
      const std::vector<double> times = timesAround(file, at, 1.0);
      const auto best = std::ranges::min_element(times, {}, [at](double time) { return std::abs(time - at); });
      return best != times.end() ? *best : at;
    } catch (const Failure&) {
      return at;
    }
  }

  double nextPicture(const fs::path& file, double at, bool forward) {
    constexpr double kSame = 0.0005;
    try {
      const std::vector<double> times = timesAround(file, at, 1.0);
      if (forward) {
        const auto next = std::ranges::find_if(times, [at](double time) { return time > at + kSame; });
        return next != times.end() ? *next : at;
      }
      const auto before = std::ranges::find_if(times.rbegin(), times.rend(), [at](double time) { return time < at - kSame; });
      return before != times.rend() ? *before : at;
    } catch (const Failure&) {
      return at;
    }
  }

  Facts look(const fs::path& file) {
    const std::atomic<bool> stop{false};
    try {
      Reader reader(file, stop);
      const auto pictures = reader.streams(AVMEDIA_TYPE_VIDEO);
      if (pictures.empty() || reader.input().duration <= 0) {
        return {};
      }
      reader.use(pictures.front());
      (void)decoderOf(reader.stream());
      const Shape shape = shapeOf(reader.stream());
      Facts out{.length = static_cast<double>(reader.input().duration) / AV_TIME_BASE,
                .width = static_cast<int>(av_rescale(shape.width, shape.aspect.num, shape.aspect.den)), .height = shape.height,
                .storedWidth = shape.width, .storedHeight = shape.height, .storedTurns = quarters(-shape.rotation)};
      if (std::lround(shape.rotation / 90.0) % 2 != 0) {
        std::swap(out.width, out.height);
      }
      return out.width > 0 && out.height > 0 ? out : Facts{};
    } catch (const Failure&) {
      return {};
    }
  }

  std::vector<Picture> pictures(const fs::path& file, const View& view, const std::vector<double>& times, double slack, int width,
                                int height, const std::atomic<bool>& stop) {
    std::vector<Picture> out(times.size());
    try {
      Reader reader(file, stop);
      const auto streams = reader.streams(AVMEDIA_TYPE_VIDEO);
      if (streams.empty() || width <= 0 || height <= 0) {
        return out;
      }
      reader.use(streams.front());
      const Shape shape = shapeOf(reader.stream(), view);
      // Small first, then the colours: a large picture in its full range takes long to bring into a screen's.
      std::unique_ptr<Fit> smaller;
      std::unique_ptr<Fit> colours;
      const auto keep = [&](AVFrame& frame, Picture& picture) {
        Shape own = shape;
        own.width = frame.width;
        own.height = frame.height;
        own.format = static_cast<AVPixelFormat>(frame.format);
        const bool high = highRange(shape.transfer);
        Shape small = own;
        small.width = width;
        small.height = height;
        small.aspect = {1, 1};
        small.rotation = 0.0;
        small.format = high ? AV_PIX_FMT_YUV444P10 : AV_PIX_FMT_RGBA;
        if (smaller == nullptr) {
          smaller = std::make_unique<Fit>(frame, own, view, small, reader.stream().time_base, true);
        }
        Frame fitted = (*smaller)(frame);
        if (high) {
          Shape shown = small;
          shown.format = AV_PIX_FMT_RGBA;
          shown.primaries = AVCOL_PRI_BT709;
          shown.transfer = AVCOL_TRC_BT709;
          shown.space = AVCOL_SPC_BT709;
          if (colours == nullptr) {
            colours = std::make_unique<Fit>(*fitted, small, View{}, shown, reader.stream().time_base);
          }
          fitted = (*colours)(*fitted);
        }
        picture = {.width = width, .height = height, .pixels = std::vector<std::uint8_t>(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4)};
        const std::size_t line = static_cast<std::size_t>(width) * 4;
        for (int y = 0; y < height; ++y) {
          std::copy_n(fitted->data[0] + static_cast<std::ptrdiff_t>(y) * fitted->linesize[0], line,
                      picture.pixels.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(y) * line));
        }
      };
      for (std::size_t i = 0; i < times.size();) {
        // Goes on through the following ones while they are near, else from another place in the file.
        const std::size_t before = i;
        constexpr double kNear = 4.0;
        Frame last = newFrame();
        decode(reader, times[i], [&](AVFrame& frame, double at) {
          while (i < times.size() && at >= times[i] - slack) {
            keep(frame, out[i]);
            ++i;
          }
          av_frame_unref(last.get());
          good(av_frame_ref(last.get(), &frame), "frame");
          return i < times.size() && times[i] - at < kNear;
        });
        if (i == before) {
          if (last->width > 0) {
            keep(*last, out[i]); // past the last picture
          }
          ++i;
        }
      }
    } catch (const Failure& failure) {
      if (failure.error != Error::Stopped) {
        kLog.debug("no pictures of {}: {}", file.string(), failure.detail);
      }
    }
    return out;
  }

} // namespace video_cut
