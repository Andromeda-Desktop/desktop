#include "viewer_window.h"

#include "photo_button.h"
#include "save_file.h"
#include "util/secure_wipe.h"
#include "core/input/pointer_axis.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "app/command_table.h"
#include "app/print_dialog.h"
#include "app/state_store.h"
#include "share/link_share.h"
#include "share/share_menu.h"
#include "core/text_clipboard.h"
#include "core/input/cursor_shape.h"
#include "ui/controls/alert.h"
#include "core/deferred_call.h"
#include "core/files/directory_scanner.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_chord.h"
#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "system/launch_context.h"
#include "render/core/texture_manager.h"
#include "render/scene/input_area.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/segmented.h"
#include "ui/controls/selection_list.h"
#include "ui/controls/label.h"
#include "ui/controls/input.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/wayland_seat.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <ctime>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

#include <glib.h>
#include <charconv>
#include <cstring>
#include <array>
#include <format>
#include <gio/gio.h>
#include <linux/input-event-codes.h>
#include <wayland-client-protocol.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr std::size_t kMaxResultRows = 200;
    constexpr float kThumbWidth = 104.0F;
    constexpr std::uint32_t kMaxRenderWidth = 8192;
    // Device px: a whole page renders at most this wide; past it, kTile x kTile tiles show the part in view.
    constexpr std::uint32_t kBaseWidth = 2048;
    constexpr std::uint32_t kTile = 512;
    constexpr std::uint32_t kInkRgb = 0x1f5fd6;
    constexpr std::uint32_t kNoteRgb = 0xffd400;
    constexpr float kNoteIcon = 20.0F; // points: the side of the icon the helper gives a note
    constexpr float kStampHandle = 12.0F; // logical px: the resize handle's side, and its grab reach
    constexpr float kStampMinWidth = 24.0F; // points
    constexpr float kInkWidth = 2.0F; // points: the helper's INK_WIDTH
    constexpr std::uint32_t kMaxPageHeight = 16384;
    constexpr std::uint32_t kImageBox = 8192;
    constexpr std::uint32_t kTextBox = 8000; // a picture for the text reader: at most picture_text::kMaxPixels
    // proto MAX_PAYLOAD: a longer request ends the helper.
    constexpr std::size_t kMaxQuery = 256;
    // Symbol and name of each ViewerWindow::Tool.
    constexpr std::array<std::pair<const char*, const char*>, 5> kTools{
        {{"cursor-text", "viewer.tools.select-text"}, {"highlight", "viewer.tools.highlight"}, {"note", "viewer.tools.note"},
         {"pencil", "viewer.tools.draw"}, {"signature", "viewer.tools.sign"}}};

    std::string pdfFailure(const preview::HelperReply& reply) {
      if (reply.msg.op != preview::op::Error) {
        return i18n::tr("viewer.errors.helper");
      }
      const auto reason = [&] {
        switch (reply.msg.a) {
        case preview::kNotPdf: return i18n::tr("viewer.errors.not-pdf");
        case preview::kDamaged: return i18n::tr("viewer.errors.damaged");
        case preview::kEncryption: return i18n::tr("viewer.errors.encryption");
        case preview::kPermission: return i18n::tr("viewer.errors.permission");
        case preview::kMissing: return i18n::tr("viewer.errors.missing");
        default: return i18n::tr("viewer.errors.invalid-pdf");
        }
      }();
      const std::string detail(reply.payload.begin(), reply.payload.end());
      return detail.empty() || !g_utf8_validate(detail.c_str(), static_cast<gssize>(detail.size()), nullptr)
          ? reason : i18n::tr("viewer.errors.details", "reason", reason, "detail", detail);
    }

    std::string contentTypeOf(const std::filesystem::path& path, std::string& failure) {
      GFile* file = g_file_new_for_path(path.c_str());
      GError* error = nullptr;
      GFileInfo* info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE, G_FILE_QUERY_INFO_NONE,
                                          nullptr, &error);
      if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED)) {
        failure = i18n::tr("viewer.errors.permission");
      } else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
        failure = i18n::tr("viewer.errors.missing");
      }
      g_clear_error(&error);
      std::string type;
      if (info != nullptr) {
        if (const char* t = g_file_info_get_content_type(info); t != nullptr) {
          type = t;
        }
        g_object_unref(info);
      }
      g_object_unref(file);
      return type;
    }

    // Cuts at a UTF-8 character boundary.
    std::string capQuery(std::string query) {
      if (query.size() <= kMaxQuery) {
        return query;
      }
      std::size_t end = kMaxQuery;
      while (end > 0 && (static_cast<unsigned char>(query[end]) & 0xC0U) == 0x80U) {
        --end;
      }
      query.resize(end);
      return query;
    }

    std::vector<RectF> readRects(const std::uint8_t* bytes, std::size_t count) {
      std::vector<RectF> rects(count);
      std::memcpy(rects.data(), bytes, count * sizeof(RectF));
      return rects;
    }

    // One line of the hit's text: whitespace runs collapse, and a hit far into the line starts the text near it.
    std::string snippetAround(const std::string& line, const std::string& query) {
      std::string text;
      for (const char c : line) {
        const bool space = c == ' ' || c == '\n' || c == '\r' || c == '\t';
        if (!space || (!text.empty() && text.back() != ' ')) {
          text.push_back(space ? ' ' : c);
        }
      }
      const auto lower = [](std::string v) {
        std::ranges::transform(v, v.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return v;
      };
      constexpr std::size_t kLead = 24; // bytes of context before the hit
      const std::size_t at = lower(text).find(lower(query));
      if (at != std::string::npos && at > kLead) {
        std::size_t from = text.find(' ', at - kLead);
        from = from == std::string::npos || from >= at ? at - kLead : from + 1;
        while (from > 0 && (static_cast<unsigned char>(text[from]) & 0xC0) == 0x80) {
          --from; // a UTF-8 continuation byte: start at its lead byte
        }
        text = "…" + text.substr(from);
      }
      return text;
    }

    // Pango markup of a snippet: each case-insensitive match of `query` on an accent wash, as on the page.
    std::string hitMarkup(std::string_view text, const std::string& query, bool current) {
      const auto escape = [](std::string& out, std::string_view part) {
        for (const char c : part) {
          out += c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : std::string(1, c);
        }
      };
      std::string lower(text);
      std::string needle(query);
      for (std::string* v : {&lower, &needle}) {
        std::ranges::transform(*v, v->begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      }
      const Color c = colorForRole(current ? ColorRole::TermFindHitCurrent : ColorRole::TermFindHit);
      const auto byte = [](float v) { return static_cast<unsigned>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F)); };
      const Color ink = colorForRole(ColorRole::Label1);
      const std::string open = std::format(
          R"(<span background="#{:02x}{:02x}{:02x}" bgalpha="{}%" foreground="#{:02x}{:02x}{:02x}" fgalpha="{}%">)",
          byte(c.r), byte(c.g), byte(c.b), std::max(1L, std::lround(c.a * 100.0F)), byte(ink.r), byte(ink.g),
          byte(ink.b), std::max(1L, std::lround(ink.a * 100.0F)));
      std::string out;
      std::size_t from = 0;
      for (std::size_t at = needle.empty() ? std::string::npos : lower.find(needle); at != std::string::npos;
           at = lower.find(needle, from)) {
        escape(out, text.substr(from, at - from));
        out += open;
        escape(out, text.substr(at, needle.size()));
        out += "</span>";
        from = at + needle.size();
      }
      escape(out, text.substr(from));
      return out;
    }

    std::vector<std::uint8_t> areaPayload(const RectF& r) {
      std::vector<std::uint8_t> out(16);
      const float v[4] = {std::min(r.x0, r.x1), std::min(r.y0, r.y1), std::max(r.x0, r.x1), std::max(r.y0, r.y1)};
      std::memcpy(out.data(), v, sizeof(v));
      return out;
    }
  } // namespace

  ViewerWindow::ViewerWindow(
      AppLoop& loop, AppWindow& window, StateStore& state, RenderBudget& budget, TextShared& text
  )
      : m_loop(loop), m_window(window), m_state(state), m_budget(budget), m_text(text) {
    initText();
  }

  void ViewerWindow::takeJob() {
    ++m_inFlight;
    ++m_budget.inFlight;
  }

  void ViewerWindow::endJob() {
    --m_inFlight;
    --m_budget.inFlight;
    if (m_budget.released) {
      m_budget.released(this);
    }
  }

  void ViewerWindow::releaseJobs() {
    m_budget.inFlight -= std::exchange(m_inFlight, 0);
    if (m_budget.released) {
      m_budget.released(this);
    }
  }

  // A rebuilt ScrollView clamps its offset to its content, which is empty until the first layout: restore after it.
  void ViewerWindow::onLayout(bool active) {
    if (active && m_focusPassword && m_password != nullptr) {
      m_focusPassword = false;
      m_window.input().setFocus(m_password->inputArea());
    }
    // Once per rebuild: a document shorter than the old offset clamps, and must not loop.
    // A placed note's field takes the keys at once.
    if (active && m_pendingNote && m_pendingNote->focus && m_pendingNote->field != nullptr) {
      m_pendingNote->focus = false;
      m_window.input().setFocus(m_pendingNote->field->inputArea());
    }
    // Fit page follows the view height, known only after layout.
    bool rebuilding = false;
    if (m_scroll != nullptr && m_model.fit() == DocumentModel::Fit::Page &&
        m_model.setViewportHeight(m_scroll->height() - 2.0F * Tokens::componentPagePadding * m_window.uiScale())) {
      refreshZoom();
      rebuild(kPages);
      rebuilding = true;
    }
    // Another screen: its pixels are smaller or larger than those the pages were drawn for.
    if (std::exchange(m_listFilled, false) || (m_mode == Mode::Pdf && m_pixels != m_window.pixelScale())) {
      requestVisiblePages();
      m_window.input().syncPointerHover();
    }
    // The remembered page: its box is final once no rebuild for a new fit is pending.
    if (m_restorePage && m_scroll != nullptr && !rebuilding) {
      m_scrollOffset = m_model.pageBox(*m_restorePage).y0;
      m_restorePage.reset();
      m_restoreScroll = true;
    }
    if (m_restoreScroll && m_scroll != nullptr) {
      m_restoreScroll = false;
      if (m_scroll->scrollOffset() != m_scrollOffset) {
        m_scroll->setScrollOffset(m_scrollOffset);
        m_window.invalidate();
      }
      saveViewState(); // also when the page kept its offset under a new page view
    }
    updateTextShown();
  }

  ViewerWindow::~ViewerWindow() {
    m_window.animations().cancel(m_arrowFade);
    resetColumn(); // its springs call into this document
    if (unsaved()) {
      kLog.info("unsaved edits dropped: {}", m_path.string());
    }
    m_reader.reset();
    m_decoder.cancel();
    dropHelper();
    m_budget.inFlight -= m_inFlight;
    unloadTextures();
  }

  void ViewerWindow::unloadTextures() {
    std::vector<TextureHandle> textures = std::move(m_dropped);
    textures.push_back(m_photo.texture);
    for (const auto* pages : {&m_pages, &m_thumbs}) {
      std::ranges::transform(*pages, std::back_inserter(textures), &Page::texture);
    }
    for (const auto& [key, tile] : m_tiles) {
      textures.push_back(tile.px.texture);
    }
    std::erase_if(textures, [](const TextureHandle& texture) { return !texture.valid(); });
    // The textures are gone with their GL context: the session ended with the document open.
    if (textures.empty() || !m_loop.renderContext().glReady()) {
      return;
    }
    TextureManager& manager = m_loop.renderContext().textureManager();
    for (TextureHandle& texture : textures) {
      manager.unload(texture);
    }
  }

  void ViewerWindow::dropHelper() {
    if (m_helper) {
      m_loop.removeSource(m_helper.get());
      m_helper.reset();
    }
  }

  void ViewerWindow::open(const std::filesystem::path& path, std::optional<FileId> file, const DocumentGroup& group) {
    m_identity = file;
    ++m_generation;
    m_decoder.cancel();
    m_decoding.clear();
    if (m_reader) {
      m_reader->show({}); // before the helper that renders for it goes
    }
    m_pageText.clear();
    m_showText = false;
    dropHelper();
    m_edits.clear();
    m_undone.clear();
    m_readding = 0;
    m_stamp.reset();
    m_savedDepth = 0;
    m_pendingNote.reset();
    m_signing = false;
    m_drawing = false;
    m_path = path;
    for (Page& page : m_pages) {
      dropPage(page);
    }
    for (Page& page : m_thumbs) {
      dropPage(page);
    }
    m_pages.clear();
    m_thumbs.clear();
    for (auto& [key, tile] : m_tiles) {
      dropTile(tile);
    }
    m_tiles.clear();
    m_jobs.clear();
    releaseJobs();
    m_pendingInk.clear();
    m_comment.reset();
    dropPhoto();
    m_photoAhead.reset();
    m_selection.reset();
    m_searchText.clear();
    m_model.clearSearch();
    m_scrollOffset = 0.0F;
    m_restorePage.reset();
    m_savedView.reset();
    m_hOffset = 0.0F;
    resetColumn();
    m_error.clear();
    updateTitle();
    std::string failure;
    const auto kind = preview::kindForContentType(contentTypeOf(path, failure));
    if (!failure.empty()) {
      fail(std::move(failure));
    } else if (kind == preview::FileKind::Pdf || g_ascii_strcasecmp(path.extension().c_str(), ".pdf") == 0) {
      openPdf();
    } else if (kind == preview::FileKind::Image) {
      setPhotoSet(group);
      openImage();
    } else {
      fail(i18n::tr("viewer.errors.unsupported"));
    }
    rebuild();
  }

  void ViewerWindow::fail(std::string reason) {
    m_mode = Mode::Error;
    m_error = std::move(reason);
    rebuild();
  }

  void ViewerWindow::unlock() {
    if (m_mode != Mode::Locked || m_password == nullptr || m_password->value().empty()) {
      return;
    }
    const auto& value = m_password->value();
    if (value.size() > preview::kMaxPayload || value.find('\0') != std::string::npos) {
      m_error = i18n::tr("viewer.locked.invalid", "limit", preview::kMaxPayload);
      m_focusPassword = true;
      rebuild(kPages);
    } else {
      ++m_generation;
      dropHelper();
      m_identity = FileId::read(m_path); // the helper opens the file again
      openPdf(value);
    }
    m_password->setValue("");
  }

  void ViewerWindow::openPdf(const std::string& password) {
    m_mode = Mode::Loading;
    m_helper = preview::HelperClient::start(preview::HelperKind::Pdf, m_path.string());
    m_paper = Paper::White; // a new helper draws on white
    if (!m_helper) {
      fail(i18n::tr("viewer.errors.helper"));
      return;
    }
    m_loop.addSource(m_helper.get());
    std::vector<std::uint8_t> bytes(password.begin(), password.end());
    m_helper->request({.op = preview::op::Info}, bytes,
                      [this, generation = m_generation, withPassword = !password.empty()](const preview::HelperReply& reply) {
      if (generation != m_generation) {
        return;
      }
      if (reply.msg.op != preview::op::InfoReply || reply.msg.b == 0) {
        DeferredCall::callLaterIfAlive(m_alive, [this, generation] {
          if (generation == m_generation) {
            dropHelper();
          }
        });
        if (reply.msg.op == preview::op::Error && reply.msg.a == preview::kPasswordRequired) {
          m_mode = Mode::Locked;
          m_focusPassword = true;
          m_error = withPassword ? i18n::tr("viewer.locked.wrong") : "";
          rebuild();
        } else {
          fail(pdfFailure(reply));
        }
        return;
      }
      m_error.clear();
      m_encrypted = withPassword;
      m_model.reset(std::min<std::uint32_t>(reply.msg.b, 100000), static_cast<float>(reply.msg.c) / 100.0F,
                    static_cast<float>(reply.msg.d) / 100.0F);
      m_pages.assign(m_model.pageCount(), {});
      m_thumbs.assign(m_model.pageCount(), {});
      m_links.assign(m_model.pageCount(), {});
      m_marks.assign(m_model.pageCount(), {});
      m_pageText.assign(m_model.pageCount(), PageText::Unasked);
      m_outline.clear();
      if (m_model.pageCount() > 1) {
        requestSizes(0);
      } else {
        showPdf();
      }
    });
    if (!bytes.empty()) {
      util::secureWipe(bytes.data(), bytes.size());
    }
  }

  void ViewerWindow::requestSizes(std::size_t first) {
    m_helper->request({.op = preview::op::Sizes, .a = static_cast<std::uint32_t>(first)},
                      [this, first, generation = m_generation](const preview::HelperReply& reply) {
                        if (generation != m_generation) {
                          return;
                        }
                        const bool shown = m_mode == Mode::Pdf;
                        const std::size_t page = shown ? m_restorePage.value_or(currentPage()) : 0;
                        std::size_t next = m_model.pageCount();
                        bool changed = false;
                        if (reply.msg.op == preview::op::SizesReply && reply.data != nullptr) {
                          const auto bytes = reply.data->bytes();
                          const std::size_t count = std::min<std::size_t>(reply.msg.b, bytes.size() / (2 * sizeof(float)));
                          for (std::size_t i = 0; i < count; ++i) {
                            float size[2];
                            std::memcpy(size, bytes.data() + i * sizeof(size), sizeof(size));
                            changed = m_model.setPageSize(first + i, size[0], size[1]) || changed;
                          }
                          next = count > 0 ? first + count : next;
                        }
                        if (changed) {
                          kLog.info("the pages differ in size");
                        }
                        if (!shown) {
                          showPdf();
                        } else if (changed) {
                          resetColumn();
                          m_restorePage = page; // its place is known once the new sizes are laid out
                          refreshZoom();
                          rebuild(kPages | kSidebar);
                        }
                        if (next < m_model.pageCount()) {
                          requestSizes(next);
                        }
                      });
  }

  void ViewerWindow::showPdf() {
    m_mode = Mode::Pdf;
    restoreViewState();
    requestOutline();
    kLog.info("opened pdf {} pages", m_model.pageCount());
    rebuild();
  }

  void ViewerWindow::setPhotoSet(const DocumentGroup& photos) {
    if (photos.size() > 1) {
      m_folder = photos;
      m_folderIndex = 0;
    } else {
      loadFolder();
    }
  }

  void ViewerWindow::loadFolder() {
    m_folder.clear();
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(m_path.parent_path(), ec)) {
      if (entry.is_regular_file(ec) && DirectoryScanner::isImagePath(entry.path())) {
        m_folder.push_back(entry.path());
      }
    }
    std::ranges::sort(m_folder);
    const auto it = std::ranges::find(m_folder, m_path);
    m_folderIndex = it != m_folder.end() ? static_cast<std::size_t>(it - m_folder.begin()) : 0;
  }

  void ViewerWindow::openImage() {
    if (m_photoAhead && m_photoAhead->path == m_path && m_photoAhead->version == FileId::read(m_path)) {
      showPhoto(*std::exchange(m_photoAhead, std::nullopt));
      return;
    }
    if (m_mode != Mode::Image) {
      m_mode = Mode::Loading;
    }
    if (m_decoding != m_path) {
      decodePhoto(m_path);
    }
  }

  void ViewerWindow::decodePhoto(const std::filesystem::path& path) {
    m_decoding = path;
    m_decoder.request(path.string(), kImageBox, kImageBox, [this, path, version = FileId::read(path)](preview::Pixels pixels) {
      if (m_decoding != path) {
        return;
      }
      m_decoding.clear();
      const bool shown = path == m_path;
      if (pixels.width == 0) {
        if (shown) {
          dropPhoto();
          fail(i18n::tr("viewer.errors.image-open"));
        }
        return;
      }
      const auto width = static_cast<float>(pixels.width);
      const auto height = static_cast<float>(pixels.height);
      Photo photo{.path = path, .version = version, .pixels = std::move(pixels), .width = width, .height = height};
      if (shown) {
        showPhoto(std::move(photo));
      } else {
        m_photoAhead = std::move(photo);
      }
    });
  }

  void ViewerWindow::showPhoto(Photo photo) {
    dropPhoto();
    m_photo = std::move(photo);
    m_photoPlace = {.fits = true};
    m_mode = Mode::Image;
    kLog.info("opened image {}x{}", m_photo.width, m_photo.height);
    if (m_reader && m_text.settings.selectInViewer) {
      m_textPixels = m_photo.pixels; // shares them past the upload
    }
    rebuild(kPages | kCaption);
    if (m_folder.size() > 1) {
      const auto n = static_cast<long>(m_folder.size());
      const auto& next =
          m_folder[static_cast<std::size_t>((static_cast<long>(m_folderIndex) + m_photoDirection + n) % n)];
      if (!m_photoAhead || m_photoAhead->path != next) {
        m_photoAhead.reset();
        decodePhoto(next);
      }
    }
  }

  void ViewerWindow::dropPhoto() {
    if (m_photo.texture.valid()) {
      m_dropped.push_back(m_photo.texture);
    }
    m_photo = {};
    m_textPixels = {};
    m_showText = false;
    if (m_mode == Mode::Image) {
      m_selection.reset();
      m_selecting = false;
    }
  }

  TextureHandle ViewerWindow::photoTexture(Renderer& renderer) {
    TextureManager& textures = renderer.textureManager();
    if (!m_photo.pixels.bytes.empty()) {
      const preview::Pixels& px = m_photo.pixels;
      m_photo.texture = textures.loadFromRaw(px.bytes.data(), px.bytes.size(), static_cast<int>(px.width),
                                             static_cast<int>(px.height), static_cast<int>(px.stride),
                                             PixmapFormat::RGBA, true);
      m_photo.pixels = {};
    } else if (m_photo.texture.valid() && m_photo.texture.generation != textures.generation()) {
      // The GL context was lost with the texture.
      m_photo.texture = {};
      decodePhoto(m_path);
    }
    return m_photo.texture;
  }

  void ViewerWindow::step(int direction) {
    // An image that failed to decode is still a place in its folder: Left and Right move on from it.
    if (m_mode == Mode::Image || ((m_mode == Mode::Loading || m_mode == Mode::Error) && !m_folder.empty() && !m_helper)) {
      if (m_folder.size() < 2) {
        return;
      }
      const auto n = static_cast<long>(m_folder.size());
      const long next = (static_cast<long>(m_folderIndex) + direction + n) % n;
      const auto path = m_folder[static_cast<std::size_t>(next)];
      ++m_generation;
      m_path = path;
      m_identity = FileId::read(m_path);
      m_photoDirection = direction;
      m_folderIndex = static_cast<std::size_t>(next);
      m_error.clear();
      updateTitle();
      openImage();
      updateTextShown(); // the picture left behind is not read on
      rebuild(kAllParts); // the sidebar names the photo too
      return;
    }
    if (m_mode == Mode::Pdf && m_scroll != nullptr) {
      m_scroll->glideTo(m_model.pageBox(m_model.stepRow(targetPage(), direction)).y0);
      onScroll();
    }
  }

  void ViewerWindow::rebuild(unsigned parts) {
    if (m_rebuild) {
      m_rebuild(parts);
    } else {
      m_window.requestRebuild();
    }
  }

  namespace {
    constexpr std::size_t kRememberedDocuments = 50;

    std::string documentKey(const std::filesystem::path& path) {
      std::error_code ec;
      const std::string full = std::filesystem::weakly_canonical(path, ec).string();
      gchar* sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, ec ? path.c_str() : full.c_str(), -1);
      std::string key(sum);
      g_free(sum);
      return key;
    }

    const char* fitName(DocumentModel::Fit fit) {
      switch (fit) {
      case DocumentModel::Fit::None:
        return "none";
      case DocumentModel::Fit::Page:
        return "page";
      case DocumentModel::Fit::Width:
        break;
      }
      return "width";
    }
  } // namespace

  namespace {
    using Paper = ViewerWindow::Paper;

    const char* paperName(Paper paper) {
      switch (paper) {
      case Paper::Cream:
        return "cream";
      case Paper::Dark:
        return "dark";
      case Paper::White:
        break;
      }
      return "white";
    }

    Paper paperNamed(std::string_view name) {
      return name == "cream" ? Paper::Cream : name == "dark" ? Paper::Dark : Paper::White;
    }

    // The helper's papers and inks (andromeda-preview/helper/src/paper.rs).
    ColorSpec paperSpec(Paper paper) {
      return fixedColorSpec(rgbHex(paper == Paper::Cream ? 0xf6eedd : paper == Paper::Dark ? 0x1b1b20 : 0xffffff));
    }

    ColorSpec inkSpec(Paper paper) {
      return fixedColorSpec(rgbHex(paper == Paper::Cream ? 0x33291b : paper == Paper::Dark ? 0xdcdce2 : 0x000000));
    }

    // The page view popover: choices as small pictures with their names under them. Sizes before the ui scale.
    namespace PageView {
      constexpr const float& kPad = Tokens::spaceP16;
      constexpr const float& kGap = Tokens::spaceP8;      // under a group's name and between a picture and its own
      constexpr const float& kBetween = Tokens::spaceP12; // between two pictures
      constexpr const float& kLine = Tokens::typeFootnote.line;
      constexpr float kPictureWidth = 72.0F;
      constexpr float kPictureHeight = 48.0F;
      constexpr const float& kTurnButton = Tokens::sizeControlM; // two of them and a gap under one name

      float width() { return 2.0F * kPad + 3.0F * kPictureWidth + 2.0F * kBetween; }
      float groupHeight() { return kLine + kGap + kPictureHeight + kGap + kLine; }
      float turnHeight() { return kLine + kGap + kTurnButton + kGap + kLine; }
      float height(bool pages) {
        return 2.0F * kPad + groupHeight() + kPad + turnHeight() + (pages ? kPad + groupHeight() : 0.0F);
      }

      std::unique_ptr<Node> choice(float s, const std::string& name, const ColorSpec& paper, const ColorSpec& ink, bool two,
                                   bool selected, std::function<void()> picked) {
        constexpr float kSheetWidth = 24.0F;
        constexpr float kSheetHeight = 34.0F;
        auto picture = ui::button({.selected = selected, .variant = ButtonVariant::Tonal, .tooltip = name,
                                   .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = kPictureWidth * s,
                                   .height = kPictureHeight * s, .onClick = std::move(picked)});
        const auto place = [s](Node& parent, std::unique_ptr<Node> node, float x, float y) {
          node->setParticipatesInLayout(false);
          node->setPosition(x * s, y * s);
          return parent.addChild(std::move(node));
        };
        const int count = two ? 2 : 1;
        float x = (kPictureWidth - static_cast<float>(count) * kSheetWidth - static_cast<float>(count - 1)) / 2.0F;
        for (int i = 0; i < count; ++i, x += kSheetWidth + 1.0F) {
          Node* sheet = place(*picture, ui::box({.fill = paper, .border = colorSpecFromRole(ColorRole::Separator), .borderWidth = 0.5F * s,
                                                 .radius = 2.0F * s, .width = kSheetWidth * s, .height = kSheetHeight * s}),
                              x, (kPictureHeight - kSheetHeight) / 2.0F);
          for (int line = 0; line < 5; ++line) {
            place(*sheet, ui::box({.fill = ink, .radius = 1.0F * s, .width = (line == 4 ? 9.0F : 16.0F) * s, .height = 1.5F * s,
                                   .opacity = 0.6F}),
                  4.0F, 7.0F + 5.0F * static_cast<float>(line));
          }
        }
        picture->setCheckBadge(selected, s, Style::scaledRadius(Tokens::radiusR8, s), false, colorSpecFromRole(ColorRole::Accent));
        return ui::column({.align = FlexAlign::Center, .gap = kGap * s}, std::move(picture),
                          ui::label({.text = name, .fontSize = Tokens::typeFootnote.size * s,
                                     .fontWeight = selected ? FontWeight::SemiBold : FontWeight::Normal,
                                     .color = colorSpecFromRole(selected ? ColorRole::Label1 : ColorRole::Label2),
                                     .height = kLine * s, .maxWidth = (kPictureWidth + kBetween) * s, .maxLines = 1}));
      }

      // Turn left and turn right, with what they turn under them.
      std::unique_ptr<Node> turns(float s, const std::string& name, const std::string& leftTip, const std::string& rightTip,
                                  std::function<void()> left, std::function<void()> right) {
        const auto button = [s](const char* glyph, const std::string& tip, std::function<void()> run) {
          return ui::button({.glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Tonal,
                             .tooltip = tip, .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = kTurnButton * s,
                             .height = kTurnButton * s, .onClick = std::move(run)});
        };
        return ui::column({.align = FlexAlign::Center, .gap = kGap * s},
                          ui::row({.align = FlexAlign::Center, .gap = kPictureWidth * s - 2.0F * kTurnButton * s},
                                  button("rotate-2", leftTip, std::move(left)),
                                  button("rotate-clockwise-2", rightTip, std::move(right))),
                          ui::label({.text = name, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                                     .height = kLine * s, .maxWidth = (kPictureWidth + kBetween) * s, .maxLines = 1}));
      }
    } // namespace PageView
  } // namespace

  void ViewerWindow::restoreViewState() {
    m_documentKey = documentKey(m_path);
    m_model.setSpreads(false);
    const auto docs = m_state.get<nlohmann::json>("/viewer/documents", nlohmann::json::object());
    if (!docs.is_object()) {
      return;
    }
    const auto it = docs.find(m_documentKey);
    if (it == docs.end() || !it->is_object()) {
      return;
    }
    std::string fit;
    float zoom = 1.0F;
    std::size_t page = 0;
    bool spreads = false;
    PageTurns turns;
    try {
      fit = it->value("fit", std::string("width"));
      zoom = it->value("zoom", 1.0F);
      page = it->value("page", std::size_t{0});
      spreads = it->value("spreads", false);
      turns.all = it->value("turn", 0) & 3;
      for (const auto& own : it->value("turned", std::vector<std::pair<std::size_t, int>>{})) {
        if (own.first < m_model.pageCount()) {
          turns.pages[own.first] = own.second & 3;
        }
      }
    } catch (const nlohmann::json::exception&) {
      kLog.warn("bad view state for {}", m_path.string());
      return;
    }
    m_model.setSpreads(spreads);
    if (turns != PageTurns{}) {
      kLog.info("the pages are turned as they were left");
    }
    m_model.setTurns(std::move(turns));
    if (fit == "page") {
      m_model.fitPage();
    } else if (fit == "none") {
      m_model.setZoom(zoom);
    }
    if (page > 0 && page < m_model.pageCount()) {
      m_restorePage = page;
    }
  }

  void ViewerWindow::saveViewState() {
    if (m_mode != Mode::Pdf || m_scroll == nullptr || m_restorePage) {
      return;
    }
    // Where a scroll under way ends: the window may close before it gets there.
    const ViewState view{.page = targetPage(), .fit = m_model.fit(), .zoom = m_model.zoom(), .spreads = m_model.spreads(),
                         .turns = m_model.turns()};
    if (m_savedView == view) {
      return;
    }
    m_savedView = view;
    auto docs = m_state.get<nlohmann::json>("/viewer/documents", nlohmann::json::object());
    if (!docs.is_object()) {
      docs = nlohmann::json::object();
    }
    nlohmann::json entry = {{"page", view.page}, {"fit", fitName(view.fit)}, {"zoom", view.zoom}, {"spreads", view.spreads},
                            {"pages", m_model.pageCount()}, {"time", static_cast<std::int64_t>(std::time(nullptr))}};
    if (view.turns != PageTurns{}) {
      entry["turn"] = view.turns.all;
      entry["turned"] = std::vector<std::pair<std::size_t, int>>(view.turns.pages.begin(), view.turns.pages.end());
    }
    // For Keep reading. The state file is JSON, which holds UTF-8 alone.
    if (const std::string path = m_path.string(); g_utf8_validate(path.data(), static_cast<gssize>(path.size()), nullptr)) {
      entry["path"] = path;
    }
    docs[m_documentKey] = std::move(entry);
    while (docs.size() > kRememberedDocuments) {
      const auto time = [](const nlohmann::json& entry) {
        return entry.is_object() ? entry.value("time", std::int64_t{0}) : std::int64_t{0};
      };
      auto oldest = docs.begin();
      for (auto entry = docs.begin(); entry != docs.end(); ++entry) {
        if (time(*entry) < time(*oldest)) {
          oldest = entry;
        }
      }
      docs.erase(oldest);
    }
    m_state.set("/viewer/documents", std::move(docs));
  }

  void ViewerWindow::setSpreads(bool spreads) {
    if (m_mode != Mode::Pdf || m_model.spreads() == spreads) {
      return;
    }
    const std::size_t page = m_restorePage.value_or(currentPage());
    resetColumn();
    m_model.setSpreads(spreads);
    m_restorePage = page; // its place is known once the new rows are laid out
    m_hOffset = 0.0F;
    refreshZoom();
    kLog.info("{} a row", spreads ? "two pages" : "one page");
    rebuild(kPages | kSidebar);
  }

  RectF ViewerWindow::fromFile(std::size_t page, const RectF& area) const {
    const int turn = m_model.turns().of(page);
    PageSize size = m_model.pageSize(page);
    if (turn % 2 == 1) {
      std::swap(size.width, size.height);
    }
    return turned(area, turn, size);
  }

  RectF ViewerWindow::toFile(std::size_t page, const RectF& area) const {
    return turned(area, -m_model.turns().of(page), m_model.pageSize(page));
  }

  annot::Point ViewerWindow::toFile(std::size_t page, annot::Point at) const {
    const RectF area = toFile(page, RectF{at.x, at.y, at.x, at.y});
    return {area.x0, area.y0};
  }

  std::uint32_t ViewerWindow::renderPage(std::size_t page) const {
    return static_cast<std::uint32_t>(page) | static_cast<std::uint32_t>(m_model.turns().of(page)) << preview::kTurnShift;
  }

  void ViewerWindow::turnPage(std::size_t page, int quarters) {
    PageTurns turns = m_model.turns();
    turns.turnPage(page, quarters);
    setTurns(std::move(turns));
  }

  void ViewerWindow::turnAll(int quarters) {
    PageTurns turns = m_model.turns();
    turns.turnAll(quarters);
    setTurns(std::move(turns));
  }

  void ViewerWindow::setTurns(PageTurns turns) {
    if (m_mode != Mode::Pdf || turns == m_model.turns()) {
      return;
    }
    const std::size_t shown = m_restorePage.value_or(currentPage());
    const auto step = [&](std::size_t page) { return (turns.of(page) - m_model.turns().of(page)) & 3; };
    const auto turn = [&](std::size_t page, RectF& area) { area = turned(area, step(page), m_model.pageSize(page)); };
    const auto turnPoint = [&](std::size_t page, annot::Point& at) {
      RectF area{at.x, at.y, at.x, at.y};
      turn(page, area);
      at = {area.x0, area.y0};
    };
    const auto forget = [this](Page& page, const std::vector<Image*>& images, std::size_t i) {
      if (page.texture.valid() && i < images.size() && images[i] != nullptr) {
        m_window.updateInPlace([&](Renderer& renderer) { images[i]->setExternalTexture(renderer, {}); });
      }
      dropPage(page);
    };
    // What the user is in the middle of ends; what stands on the pages goes round with them.
    m_selecting = false;
    m_drawing = false;
    m_stroke.clear();
    m_lastClick = {};
    closeComment();
    for (std::size_t i = 0; i < m_pages.size(); ++i) {
      if (step(i) == 0) {
        continue;
      }
      for (Link& link : m_links[i].links) {
        turn(i, link.area);
      }
      for (Mark& mark : m_marks[i].marks) {
        turn(i, mark.area);
      }
      forget(m_pages[i], m_pageImages, i);
      forget(m_thumbs[i], m_thumbImages, i);
    }
    for (auto it = m_tiles.begin(); it != m_tiles.end();) {
      if (step(it->second.page) != 0) {
        dropTile(it->second);
        it = m_tiles.erase(it);
      } else {
        ++it;
      }
    }
    if (m_selection && m_selection->words && step(m_selection->page) != 0) {
      m_selection.reset(); // words of a scan: the page is read again as it stands now
    }
    if (m_selection) {
      RectF drag{m_selection->x0, m_selection->y0, m_selection->x1, m_selection->y1};
      turn(m_selection->page, drag);
      m_selection->x0 = drag.x0;
      m_selection->y0 = drag.y0;
      m_selection->x1 = drag.x1;
      m_selection->y1 = drag.y1;
      for (RectF& r : m_selection->rects) {
        turn(m_selection->page, r);
      }
    }
    for (PendingInk& ink : m_pendingInk) {
      for (annot::Point& p : ink.stroke) {
        turnPoint(ink.page, p);
      }
    }
    if (m_pendingNote) {
      turnPoint(m_pendingNote->page, m_pendingNote->at);
    }
    if (m_stamp) {
      m_stamp->drag = StampFocus::Drag::None;
      turn(m_stamp->page, m_stamp->at);
      m_stamp->box = m_stamp->at;
    }
    resetColumn();
    m_model.setTurns(std::move(turns));
    m_restorePage = shown; // its place is known once the turned pages are laid out
    m_hOffset = 0.0F;
    refreshZoom();
    kLog.info("page {} is turned by {}, the others by {}", shown + 1, 90 * m_model.turns().of(shown), 90 * m_model.turns().all);
    rebuild(kPages | kSidebar);
  }

  void ViewerWindow::setPaper(Paper paper) {
    if (m_mode != Mode::Pdf || paper == m_paper) {
      return;
    }
    m_state.set("/viewer/paper", std::string(paperName(paper)));
    kLog.info("paper {}", paperName(paper));
    m_window.requestRebuild(); // every pane beside this one follows
  }

  void ViewerWindow::followPaper() {
    const Paper paper = paperNamed(m_state.get<std::string>("/viewer/paper", "white"));
    if (paper == m_paper || !m_helper) {
      return;
    }
    m_paper = paper;
    m_helper->notify({.op = preview::op::Paper, .a = paper == Paper::Dark    ? preview::kPaperDark
                                                     : paper == Paper::Cream ? preview::kPaperCream
                                                                             : preview::kPaperWhite});
    // The old pictures stay until the new ones come.
    for (auto* pages : {&m_pages, &m_thumbs}) {
      for (Page& page : *pages) {
        page.requestedWidth = 0;
      }
    }
    for (auto& [key, tile] : m_tiles) {
      tile.pageWidth = 0;
    }
    DeferredCall::callLaterIfAlive(m_alive, [this, generation = m_generation] {
      if (generation == m_generation) {
        requestVisiblePages();
      }
    });
  }

  void ViewerWindow::openPageView() {
    const Node* anchor = m_viewButton != nullptr && m_viewButton->visible() ? m_viewButton : m_zoomLabel;
    if (m_mode != Mode::Pdf || anchor == nullptr) {
      return;
    }
    m_window.openPopover(
        anchor, PageView::width(), PageView::height(m_model.pageCount() > 1), [this](float scale) { return buildPageView(scale); },
        AppPopover::Side::Below, [this, alive = std::weak_ptr<bool>(m_alive)](bool open) {
          if (!alive.expired() && m_viewButton != nullptr) {
            m_viewButton->setHoveredVisual(open);
          }
        });
  }

  std::unique_ptr<Node> ViewerWindow::buildPageView(float scale) {
    auto panel = ui::column({.align = FlexAlign::Start, .padding = PageView::kPad * scale, .fillWidth = true, .fillHeight = true});
    const auto group = [&](const char* name) {
      panel->addChild(ui::label({.text = i18n::tr(name), .fontSize = Tokens::typeFootnote.size * scale,
                                 .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label2),
                                 .height = PageView::kLine * scale, .maxLines = 1}));
      panel->addChild(ui::node({.height = PageView::kGap * scale}));
      return static_cast<Flex*>(panel->addChild(ui::row({.align = FlexAlign::Start, .gap = PageView::kBetween * scale})));
    };
    // The pick lands after the click: both rebuild what the pointer is on.
    const auto pick = [this](auto apply) {
      return [this, apply] {
        DeferredCall::callLaterIfAlive(m_alive, [this, apply] {
          apply();
          m_window.refreshPopover();
        });
      };
    };
    if (m_model.pageCount() > 1) {
      Flex* pages = group("viewer.page-view.pages");
      for (const bool two : {false, true}) {
        pages->addChild(PageView::choice(scale, i18n::tr(two ? "viewer.page-view.two" : "viewer.page-view.one"),
                                         paperSpec(m_paper), inkSpec(m_paper), two, m_model.spreads() == two,
                                         pick([this, two] { setSpreads(two); })));
      }
      panel->addChild(ui::node({.height = PageView::kPad * scale}));
    }
    Flex* papers = group("viewer.page-view.paper");
    const Paper now = paperNamed(m_state.get<std::string>("/viewer/paper", "white"));
    for (const Paper paper : {Paper::White, Paper::Cream, Paper::Dark}) {
      papers->addChild(PageView::choice(scale, i18n::tr(std::string("viewer.page-view.") + paperName(paper)), paperSpec(paper),
                                        inkSpec(paper), false, now == paper, pick([this, paper] { setPaper(paper); })));
    }
    panel->addChild(ui::node({.height = PageView::kPad * scale}));
    Flex* turns = group("viewer.page-view.turn");
    const auto by = [&](void (ViewerWindow::*turn)()) { return pick([this, turn] { (this->*turn)(); }); };
    turns->addChild(PageView::turns(scale, i18n::tr("viewer.page-view.this-page"), i18n::tr("viewer.commands.turn-left"),
                                    i18n::tr("viewer.commands.turn-right"), by(&ViewerWindow::turnPageLeft),
                                    by(&ViewerWindow::turnPageRight)));
    if (m_model.pageCount() > 1) {
      turns->addChild(PageView::turns(scale, i18n::tr("viewer.page-view.all-pages"), i18n::tr("viewer.commands.turn-all-left"),
                                      i18n::tr("viewer.commands.turn-all-right"), by(&ViewerWindow::turnAllLeft),
                                      by(&ViewerWindow::turnAllRight)));
    }
    return panel;
  }

  void ViewerWindow::goToPage(std::size_t page) {
    if (m_mode != Mode::Pdf || m_scroll == nullptr || m_model.pageCount() == 0) {
      return;
    }
    m_scroll->glideTo(m_model.pageBox(std::min(page, m_model.pageCount() - 1)).y0);
    onScroll();
  }

  std::size_t ViewerWindow::currentPage() const {
    return m_scroll != nullptr ? m_model.pageAt(m_scroll->scrollOffset() + 1.0F) : 0;
  }

  std::size_t ViewerWindow::targetPage() const {
    return m_scroll != nullptr ? m_model.pageAt(m_scroll->scrollTarget() + 1.0F) : 0;
  }

  void ViewerWindow::onScroll() {
    if (m_scroll != nullptr) {
      m_scrollOffset = m_scroll->scrollOffset();
    }
    saveViewState();
    requestVisiblePages();
    refreshLabels();
    textMoved();
    updateTextShown();
  }

  void ViewerWindow::requestLinks(std::size_t page) {
    if (page >= m_links.size() || m_links[page].state != PageLinks::State::Unasked) {
      return;
    }
    m_links[page].state = PageLinks::State::Asked;
    m_helper->request({.op = preview::op::Links, .a = static_cast<std::uint32_t>(page)},
                      [this, page, generation = m_generation](const preview::HelperReply& reply) {
                        if (generation != m_generation || page >= m_links.size()) {
                          return;
                        }
                        PageLinks& out = m_links[page];
                        out.state = PageLinks::State::Known;
                        if (reply.msg.op != preview::op::LinksReply || reply.data == nullptr) {
                          return;
                        }
                        const auto bytes = reply.data->bytes();
                        constexpr std::size_t kRecord = sizeof(RectF) + 2 * sizeof(std::uint32_t);
                        const std::size_t count = reply.msg.b;
                        std::size_t text = count * kRecord;
                        if (text > bytes.size()) {
                          return;
                        }
                        for (std::size_t r = 0; r < count; ++r) {
                          const std::uint8_t* at = bytes.data() + r * kRecord;
                          Link link;
                          std::uint32_t kind = 0;
                          std::uint32_t value = 0;
                          std::memcpy(&link.area, at, sizeof(RectF));
                          link.area = fromFile(page, link.area);
                          std::memcpy(&kind, at + sizeof(RectF), sizeof(kind));
                          std::memcpy(&value, at + sizeof(RectF) + sizeof(kind), sizeof(value));
                          if (kind == preview::kLinkPage) {
                            link.target = static_cast<std::size_t>(value);
                          } else if (kind == preview::kLinkUri && value <= bytes.size() - text) {
                            link.target = std::string(reinterpret_cast<const char*>(bytes.data()) + text, value);
                            text += value;
                          } else {
                            continue;
                          }
                          out.links.push_back(std::move(link));
                        }
                      });
  }

  const ViewerWindow::Link* ViewerWindow::linkAt(std::size_t page, float x, float y) const {
    if (page >= m_links.size()) {
      return nullptr;
    }
    for (const Link& link : m_links[page].links) {
      if (x >= link.area.x0 && x <= link.area.x1 && y >= link.area.y0 && y <= link.area.y1) {
        return &link;
      }
    }
    return nullptr;
  }

  void ViewerWindow::requestMarks(std::size_t page) {
    if (page >= m_marks.size() || !m_marks[page].stale || m_marks[page].asked) {
      return;
    }
    m_marks[page].stale = false;
    m_marks[page].asked = true;
    m_helper->request({.op = preview::op::Marks, .a = static_cast<std::uint32_t>(page)},
                      [this, page, generation = m_generation](const preview::HelperReply& reply) {
                        if (generation != m_generation || page >= m_marks.size()) {
                          return;
                        }
                        PageMarks& out = m_marks[page];
                        out.asked = false;
                        out.marks = reply.msg.op == preview::op::MarksReply && reply.data != nullptr
                            ? readMarks(reply.data->bytes(), reply.msg.b)
                            : std::vector<Mark>{};
                        for (Mark& mark : out.marks) {
                          mark.area = fromFile(page, mark.area);
                        }
                        kLog.debug("page {} has {} marks", page + 1, out.marks.size());
                        requestMarks(page); // when an edit came meanwhile
                      });
  }

  const Mark* ViewerWindow::markAt(std::size_t page, float x, float y) const {
    return page < m_marks.size() ? viewer::markAt(m_marks[page].marks, x, y) : nullptr;
  }

  void ViewerWindow::follow(const Link& link) {
    if (const auto* page = std::get_if<std::size_t>(&link.target)) {
      goToPage(*page);
      return;
    }
    // The URI comes from the file: open only web and mail links, never a local file or a program.
    const std::string& uri = std::get<std::string>(link.target);
    if (!uri.starts_with("https://") && !uri.starts_with("http://") && !uri.starts_with("mailto:")) {
      kLog.info("link not opened: {}", Private{uri});
      return;
    }
    const auto mint = [this](const std::string& appId) {
      return m_loop.wayland().requestActivationToken(m_window.wlSurface(), appId);
    };
    GError* error = nullptr;
    if (!app_launch::openUri(uri, mint, &error)) {
      kLog.warn("open {}: {}", uri, error != nullptr ? error->message : "?");
      g_clear_error(&error);
    }
  }

  // A page the helper finds no text on is a scan: its text is read from its pixels.
  void ViewerWindow::askPageText(std::size_t page) {
    m_pageText[page] = PageText::Asked;
    const PageSize whole = m_model.pageSize(page);
    m_helper->request(
        {.op = preview::op::Select, .a = static_cast<std::uint32_t>(page), .b = preview::kSelectGlyph},
        areaPayload(toFile(page, {0.0F, 0.0F, whole.width, whole.height})),
        [this, page, generation = m_generation](const preview::HelperReply& reply) {
          if (generation != m_generation || page >= m_pageText.size()) {
            return;
          }
          const bool none = reply.msg.op == preview::op::SelectReply && reply.msg.a == 0;
          m_pageText[page] = none ? PageText::Scanned : PageText::Text;
          if (none) {
            updateTextShown();
          }
        }
    );
  }

  void ViewerWindow::textPixels(
      const TextKey& key, std::function<void(std::optional<PageReader::Raster>)> done
  ) {
    if (m_mode == Mode::Image && key == textKey(0)) {
      const auto raster = [](const preview::Pixels& px) -> std::optional<PageReader::Raster> {
        if (px.width == 0) {
          return std::nullopt;
        }
        return PageReader::Raster{.picture = {.pixels = px.bytes, .width = px.width, .height = px.height,
                                              .stride = px.stride, .format = picture_text::PixelFormat::Rgba},
                                  .owner = px.owner};
      };
      if (m_textPixels.width != 0
          && std::uint64_t{m_textPixels.width} * m_textPixels.height <= picture_text::kMaxPixels) {
        done(raster(m_textPixels));
        return;
      }
      if (!m_textDecoder) {
        m_textDecoder = std::make_unique<preview::ImageDecoder>();
      }
      m_textDecoder->request(key.path, kTextBox, kTextBox,
                             [raster, done = std::move(done)](preview::Pixels px) { done(raster(px)); });
      return;
    }
    if (m_mode != Mode::Pdf || !m_helper || key.page >= m_pages.size() || key.turn != m_model.turns().of(key.page)) {
      return; // a page no longer shown, or not this way: show() ends the wait
    }
    takeJob();
    m_helper->request(
        {.op = preview::op::Render, .a = renderPage(key.page), .b = kBaseWidth, .c = kMaxPageHeight},
        [this, done = std::move(done), generation = m_generation](const preview::HelperReply& reply) {
          if (generation != m_generation) {
            return;
          }
          endJob();
          DeferredCall::callLaterIfAlive(m_alive, [this, generation] {
            if (generation == m_generation) {
              pump();
            }
          });
          const auto& m = reply.msg;
          if (m.op != preview::op::Page || reply.data == nullptr || m.b == 0 || m.c == 0 || m.b > kMaxRenderWidth
              || m.c > kMaxPageHeight || m.b > m.d / 4
              || static_cast<std::uint64_t>(m.d) * m.c > reply.data->bytes().size()) {
            done(std::nullopt);
            return;
          }
          done(PageReader::Raster{
              .picture = {.pixels = reply.data->bytes().first(std::size_t{m.d} * m.c), .width = m.b, .height = m.c,
                          .stride = m.d, .format = picture_text::PixelFormat::Bgra},
              .owner = reply.data});
        }
    );
  }

  void ViewerWindow::requestVisiblePages() {
    if (m_mode != Mode::Pdf || !m_helper || m_scroll == nullptr) {
      return;
    }
    // The queue holds what the view needs now, most needed first; what scrolled away is never sent.
    m_jobs.clear();
    const float top = m_scroll->scrollOffset();
    if (top != m_queuedTop) {
      m_scrollsUp = top < m_queuedTop;
      m_queuedTop = top;
    }
    const float view = m_scroll->height();
    const auto [viewFirst, viewLast] = m_model.visiblePages(top, top + view);
    // A whole view ahead in the scroll direction and half a view behind it.
    const auto [first, last] = m_model.visiblePages(top - view * (m_scrollsUp ? 1.0F : 0.5F),
                                                    top + view * (m_scrollsUp ? 1.5F : 2.0F));
    const float scale = m_pixels = m_window.pixelScale();
    // Keep a few rendered pages around the view; a long document must not hold every page in memory.
    constexpr std::size_t kKeep = 3;
    for (std::size_t i = 0; i < m_pages.size(); ++i) {
      if ((i + kKeep < first || i > last + kKeep) && m_pages[i].requestedWidth != 0) {
        dropPage(m_pages[i]);
        if (i < m_pageImages.size() && m_pageImages[i] != nullptr) {
          m_window.updateInPlace([&](Renderer& renderer) { m_pageImages[i]->setExternalTexture(renderer, {}); });
        }
      }
    }
    const auto queuePage = [&](std::size_t i, Job::Need need) {
      if (i >= m_pages.size()) {
        return;
      }
      requestLinks(i);
      requestMarks(i);
      const RectF box = m_model.pageBox(i);
      // Past kBaseWidth the whole page stays at that width and tiles carry the detail in view.
      const auto width = std::min(kBaseWidth, static_cast<std::uint32_t>(std::lround((box.x1 - box.x0) * scale)));
      // Render again only when the zoom changed the width noticeably.
      if (m_pages[i].requestedWidth != 0 && std::abs(static_cast<float>(m_pages[i].requestedWidth) - static_cast<float>(width))
                                                < 0.1F * static_cast<float>(width)) {
        return;
      }
      m_jobs.push_back({.kind = Job::Kind::Page, .page = i, .width = width, .need = need});
    };
    for (std::size_t i = viewFirst; i <= viewLast; ++i) {
      queuePage(i, Job::Need::PageInView);
    }
    // Outward from the view, the nearest page first.
    for (std::size_t i = viewLast + 1; i <= last; ++i) {
      queuePage(i, m_scrollsUp ? Job::Need::PageBehind : Job::Need::PageAhead);
    }
    for (std::size_t i = viewFirst; i-- > first;) {
      queuePage(i, m_scrollsUp ? Job::Need::PageAhead : Job::Need::PageBehind);
    }
    queueTiles();
    queueThumbs();
    std::ranges::stable_sort(m_jobs, {}, &Job::need);
    pump();
  }

  void ViewerWindow::queueTiles() {
    if (m_hscroll == nullptr) {
      return;
    }
    const float s = m_window.uiScale();
    const float pad = Tokens::componentPagePadding * s;
    const float top = m_scroll->scrollOffset() - pad;
    const float left = m_hscroll->scrollOffset() - pad;
    const float viewW = m_hscroll->width();
    const float viewH = m_scroll->height();
    const float column = std::max(m_hscroll->width() - 2.0F * pad, m_model.widestRow());
    std::vector<std::uint64_t> keep;
    const auto [first, last] = m_model.visiblePages(top - viewH, top + 2.0F * viewH);
    for (std::size_t i = first; i <= last && i < m_pages.size(); ++i) {
      const RectF box = m_model.pageBox(i);
      const float w = box.x1 - box.x0;
      const auto pageWidth = static_cast<std::uint32_t>(std::lround(w * m_window.pixelScale()));
      if (pageWidth <= kBaseWidth || box.y1 < top - viewH || box.y0 > top + 2.0F * viewH) {
        continue;
      }
      const float px = pageWidth / w; // device px per logical px
      const float pageX = box.x0 + (column - m_model.contentWidth()) / 2.0F;
      const auto pageHeight = static_cast<std::uint32_t>(std::lround((box.y1 - box.y0) * px));
      // The view plus one tile around it, in device px of this page.
      const float x0 = std::max(0.0F, (left - pageX) * px - kTile);
      const float x1 = std::min(static_cast<float>(pageWidth), (left + viewW - pageX) * px + kTile);
      const float y0 = std::max(0.0F, (top - box.y0) * px - kTile);
      const float y1 = std::min(static_cast<float>(pageHeight), (top + viewH - box.y0) * px + kTile);
      for (auto ty = static_cast<std::uint32_t>(y0 / kTile); static_cast<float>(ty * kTile) < y1; ++ty) {
        for (auto tx = static_cast<std::uint32_t>(x0 / kTile); static_cast<float>(tx * kTile) < x1; ++tx) {
          const std::uint64_t key = tileKey(i, tx, ty);
          keep.push_back(key);
          if (const auto it = m_tiles.find(key); it != m_tiles.end() && it->second.pageWidth == pageWidth) {
            continue;
          }
          // x0..y1 reach one tile past the view on each side.
          const bool inView = static_cast<float>((tx + 1) * kTile) > (left - pageX) * px
              && static_cast<float>(tx * kTile) < (left + viewW - pageX) * px
              && static_cast<float>((ty + 1) * kTile) > (top - box.y0) * px
              && static_cast<float>(ty * kTile) < (top + viewH - box.y0) * px;
          m_jobs.push_back({.kind = Job::Kind::Tile, .page = i, .width = pageWidth, .x = tx * kTile, .y = ty * kTile,
                            .w = std::min(kTile, pageWidth - tx * kTile), .h = std::min(kTile, pageHeight - ty * kTile),
                            .key = key, .need = inView ? Job::Need::TileInView : Job::Need::TileNear});
        }
      }
    }
    std::ranges::sort(keep);
    for (auto it = m_tiles.begin(); it != m_tiles.end();) {
      if (!std::ranges::binary_search(keep, it->first)) {
        dropTile(it->second);
        it = m_tiles.erase(it);
      } else {
        ++it;
      }
    }
  }

  void ViewerWindow::queueThumbs() {
    if (m_thumbScroll == nullptr) {
      return;
    }
    const float s = m_window.uiScale();
    const float view = m_window.contentRect().height;
    const float top = m_thumbScroll->scrollOffset() - view;
    const float bottom = m_thumbScroll->scrollOffset() + 2.0F * view;
    const auto width = static_cast<std::uint32_t>(std::lround(kThumbWidth * s * m_window.pixelScale()));
    float y = Style::spaceMd * s;
    for (std::size_t i = 0; i < m_thumbs.size(); ++i) {
      const RectF box = m_model.pageBox(i);
      const float h = kThumbWidth * s * (box.y1 - box.y0) / std::max(1.0F, box.x1 - box.x0);
      if (y + h < top || y > bottom) {
        if (m_thumbs[i].requestedWidth != 0) {
          dropPage(m_thumbs[i]);
          if (i < m_thumbImages.size() && m_thumbImages[i] != nullptr) {
            m_window.updateInPlace([&](Renderer& renderer) { m_thumbImages[i]->setExternalTexture(renderer, {}); });
          }
        }
      } else if (m_thumbs[i].requestedWidth == 0) {
        m_jobs.push_back({.kind = Job::Kind::Thumb, .page = i, .width = width, .need = Job::Need::Thumb});
      }
      y += h + Style::spaceMd * s;
    }
  }

  void ViewerWindow::requestThumbs() {
    if (m_mode != Mode::Pdf || !m_helper) {
      return;
    }
    std::erase_if(m_jobs, [](const Job& job) { return job.kind == Job::Kind::Thumb; });
    queueThumbs();
    pump();
  }

  void ViewerWindow::pump() {
    // Two in flight per window, shared by its panes: a helper works on one while the next waits, and a scroll never
    // queues stale work behind it.
    constexpr int kInFlight = 2;
    while (m_budget.inFlight < kInFlight && !m_jobs.empty() && m_helper) {
      const Job job = m_jobs.front();
      m_jobs.erase(m_jobs.begin());
      if (job.kind == Job::Kind::Tile) {
        if (const auto it = m_tiles.find(job.key); it != m_tiles.end() && it->second.pageWidth == job.width) {
          continue;
        }
        requestTile(job);
      } else {
        std::vector<Page>& cache = job.kind == Job::Kind::Page ? m_pages : m_thumbs;
        if (job.page >= cache.size() || cache[job.page].requestedWidth == job.width) {
          continue;
        }
        requestRender(cache, job.page, job.width);
      }
    }
  }

  std::uint64_t ViewerWindow::tileKey(std::size_t page, std::uint32_t tx, std::uint32_t ty) {
    return static_cast<std::uint64_t>(page) << 32U | static_cast<std::uint64_t>(ty) << 16U | tx;
  }

  void ViewerWindow::dropTile(Tile& tile) {
    if (tile.px.texture.valid()) {
      m_dropped.push_back(tile.px.texture);
    }
    if (tile.node != nullptr && tile.node->parent() != nullptr) {
      (void)tile.node->parent()->removeChild(tile.node);
      m_window.invalidate();
    }
    tile = {};
  }

  void ViewerWindow::requestTile(const Job& job) {
    // An existing tile (an edit made it stale) stays shown until its new pixels land.
    Tile& tile = m_tiles[job.key];
    tile.page = job.page;
    tile.pageWidth = job.width;
    tile.x = job.x;
    tile.y = job.y;
    takeJob();
    preview::HelperMsg msg{.op = preview::op::RenderTile, .a = renderPage(job.page), .b = job.width,
                           .c = job.x, .d = job.y, .e = job.w << 16U | job.h};
    m_helper->request(msg, [this, job, turn = m_model.turns().of(job.page), generation = m_generation](const preview::HelperReply& reply) {
      if (generation != m_generation) {
        return;
      }
      endJob();
      const auto it = m_tiles.find(job.key);
      const auto& m = reply.msg;
      const bool valid = m.op == preview::op::Page && reply.data != nullptr && m.b == job.w && m.c == job.h
          && m.b <= m.d / 4 && static_cast<std::uint64_t>(m.d) * m.c <= reply.data->bytes().size();
      if (it != m_tiles.end() && it->second.pageWidth == job.width && turn == m_model.turns().of(job.page) && valid) {
        Tile& tile = it->second;
        tile.px.pixels = reply.data;
        tile.px.width = m.b;
        tile.px.height = m.c;
        tile.px.stride = m.d;
        showTile(tile);
        kLog.debug("tile page {} at {},{} of width {}", job.page + 1, job.x, job.y, job.width);
      }
      pump();
    });
  }

  void ViewerWindow::showTile(Tile& tile) {
    if (tile.page >= m_tileLayers.size() || m_tileLayers[tile.page] == nullptr) {
      return; // the next build places it
    }
    m_window.updateInPlace([&](Renderer& renderer) {
      for (TextureHandle& texture : m_dropped) {
        renderer.textureManager().unload(texture);
      }
      m_dropped.clear();
      const TextureHandle texture = pageTexture(renderer, tile.px);
      if (tile.node == nullptr) {
        tile.node = placeTile(tile);
      }
      if (tile.node != nullptr) {
        tile.node->setExternalTexture(renderer, texture);
      }
    });
  }

  Image* ViewerWindow::placeTile(const Tile& tile) {
    Node* layer = m_tileLayers[tile.page];
    const RectF box = m_model.pageBox(tile.page);
    const float f = (box.x1 - box.x0) / static_cast<float>(tile.pageWidth); // logical px per tile px
    auto image = ui::image({.fit = ImageFit::Stretch, .width = static_cast<float>(tile.px.width) * f,
                            .height = static_cast<float>(tile.px.height) * f});
    image->setParticipatesInLayout(false);
    image->setPosition(static_cast<float>(tile.x) * f, static_cast<float>(tile.y) * f);
    return static_cast<Image*>(layer->addChild(std::move(image)));
  }

  void ViewerWindow::dropPage(Page& page) {
    if (page.texture.valid()) {
      m_dropped.push_back(page.texture);
    }
    page = {};
  }

  void ViewerWindow::showRender(std::vector<Page>& cache, std::size_t page) {
    std::vector<Image*>& images = &cache == &m_pages ? m_pageImages : m_thumbImages;
    if (page >= images.size() || images[page] == nullptr) {
      return; // the next build uploads it
    }
    m_window.updateInPlace([&](Renderer& renderer) {
      for (TextureHandle& texture : m_dropped) {
        renderer.textureManager().unload(texture);
      }
      m_dropped.clear();
      images[page]->setExternalTexture(renderer, pageTexture(renderer, cache[page]));
    });
  }

  void ViewerWindow::fillMarks(std::size_t i) {
    if (i >= m_markLayers.size() || m_markLayers[i] == nullptr) {
      return;
    }
    Node* layer = m_markLayers[i];
    while (!layer->children().empty()) {
      (void)layer->removeChild(layer->children().back().get());
    }
    const float zoom = m_model.zoom();
    const auto mark = [&](const RectF& r, ColorRole role, float opacity) {
      auto box = ui::box({.fill = colorSpecFromRole(role), .radius = 2.0F, .width = (r.x1 - r.x0) * zoom,
                          .height = (r.y1 - r.y0) * zoom, .opacity = opacity});
      box->setParticipatesInLayout(false);
      box->setPosition(r.x0 * zoom, r.y0 * zoom);
      layer->addChild(std::move(box));
    };
    const auto current = m_model.currentHit();
    const auto& hits = m_model.hits(i);
    for (std::size_t k = 0; k < hits.size(); ++k) {
      const bool isCurrent = current && current->page == i && current->index == k;
      mark(hits[k], isCurrent ? ColorRole::TermFindHitCurrent : ColorRole::TermFindHit, 1.0F);
    }
    if (m_selection && !m_selection->words && m_selection->page == i) {
      for (const RectF& r : m_selection->rects) {
        mark(r, ColorRole::Accent, 0.35F);
      }
    }
    markReadPage(*layer, i);
    for (const PendingInk& ink : m_pendingInk) {
      if (ink.page == i) {
        for (std::size_t k = 1; k < ink.stroke.size(); ++k) {
          addInkSegment(layer, ink.stroke[k - 1], ink.stroke[k]);
        }
      }
    }
    if (m_drawing && m_strokePage == i) {
      for (std::size_t k = 1; k < m_stroke.size(); ++k) {
        addInkSegment(layer, m_stroke[k - 1], m_stroke[k]);
      }
    }
    if (m_stamp && m_stamp->page == i) {
      const float s = m_window.uiScale();
      const RectF& b = m_stamp->box;
      auto frame = ui::box({.border = colorSpecFromRole(ColorRole::Accent), .borderWidth = 1.5F * s,
                            .width = (b.x1 - b.x0) * zoom, .height = (b.y1 - b.y0) * zoom});
      frame->setParticipatesInLayout(false);
      frame->setPosition(b.x0 * zoom, b.y0 * zoom);
      layer->addChild(std::move(frame));
      const float side = kStampHandle * s;
      auto handle = ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .radius = side / 2.0F, .width = side,
                             .height = side});
      handle->setParticipatesInLayout(false);
      handle->setPosition(b.x1 * zoom - side / 2.0F, b.y1 * zoom - side / 2.0F);
      layer->addChild(std::move(handle));
    }
    if (m_pendingNote && m_pendingNote->page == i) {
      const float s = m_window.uiScale();
      const float side = 14.0F * s;
      auto pin = ui::box({.fill = fixedColorSpec(rgbHex(kNoteRgb)), .radius = 3.0F * s, .width = side, .height = side});
      pin->setParticipatesInLayout(false);
      pin->setPosition(m_pendingNote->at.x * zoom - side / 2.0F, m_pendingNote->at.y * zoom - side / 2.0F);
      layer->addChild(std::move(pin));
    }
  }

  void ViewerWindow::addInkSegment(Node* layer, const annot::Point& a, const annot::Point& b) {
    // Round dots half a pen width apart read as one line; the page render replaces them.
    const float zoom = m_model.zoom();
    const float pen = kInkWidth * zoom;
    const float length = std::hypot(b.x - a.x, b.y - a.y) * zoom;
    const int steps = std::max(1, static_cast<int>(std::ceil(length / (pen * 0.5F))));
    for (int k = 1; k <= steps; ++k) {
      const float t = static_cast<float>(k) / static_cast<float>(steps);
      auto dot = ui::box({.fill = fixedColorSpec(rgbHex(kInkRgb)), .radius = pen / 2.0F, .width = pen, .height = pen});
      dot->setParticipatesInLayout(false);
      dot->setPosition((a.x + (b.x - a.x) * t) * zoom - pen / 2.0F, (a.y + (b.y - a.y) * t) * zoom - pen / 2.0F);
      layer->addChild(std::move(dot));
    }
  }

  void ViewerWindow::refreshMarks() {
    for (std::size_t i = 0; i < m_markLayers.size(); ++i) {
      fillMarks(i);
    }
    refreshLabels();
    m_window.invalidate();
  }

  void ViewerWindow::refreshLabels() {
    if (m_mode != Mode::Pdf) {
      return;
    }
    const std::size_t page = currentPage();
    // Scrolling does not overwrite a page number the user is typing.
    if (m_pageInput != nullptr && m_window.input().focusedArea() != m_pageInput->inputArea()) {
      m_pageInput->setValue(std::to_string(page + 1));
    }
    refreshResults();
    if (page != m_shownPage) {
      const float s = m_window.uiScale();
      const auto [first, last] = m_model.rowAt(page);
      const auto [oldFirst, oldLast] = m_model.rowAt(m_shownPage);
      for (const std::size_t i : {oldFirst, oldLast, first, last}) {
        if (i < m_thumbFrames.size() && m_thumbFrames[i] != nullptr) {
          const bool shown = i >= first && i <= last;
          m_thumbFrames[i]->setBorder(colorSpecFromRole(shown ? ColorRole::Accent : ColorRole::Separator),
                                      shown ? 2.0F * s : 1.0F);
        }
      }
      m_shownPage = page;
      revealThumb(page);
    }
    if (const auto entry = currentEntry(); entry != m_shownEntry) {
      if (m_outlineList != nullptr) {
        m_outlineList->setSelected(entry && *entry < m_outlineRows.size() ? m_outlineRows[*entry] : nullptr, true);
      }
      m_shownEntry = entry;
    }
    m_window.invalidate();
  }

  void ViewerWindow::revealThumb(std::size_t page) {
    if (m_thumbScroll == nullptr || m_thumbScroll->dragging() || page >= m_thumbFrames.size() || m_thumbFrames[page] == nullptr) {
      return;
    }
    const Node& thumb = *m_thumbFrames[page]->parent();
    const float margin = Style::spaceMd * m_window.uiScale();
    const float first = thumb.y() - margin;
    const float last = thumb.y() + thumb.height() + margin - m_thumbScroll->height();
    if (const float at = m_thumbScroll->scrollTarget(); at > first || at < last) {
      m_thumbScroll->glideTo(at > first ? first : last);
    }
  }

  TextureHandle ViewerWindow::pageTexture(Renderer& renderer, Page& page) {
    if (page.pixels != nullptr) {
      if (page.texture.valid()) {
        m_dropped.push_back(page.texture);
      }
      const auto bytes = page.pixels->bytes();
      page.texture = renderer.textureManager().loadFromRaw(bytes.data(), bytes.size(), static_cast<int>(page.width),
                                                           static_cast<int>(page.height), static_cast<int>(page.stride),
                                                           PixmapFormat::BGRA);
      page.pixels.reset();
    }
    if (page.texture.valid() && page.texture.generation != renderer.textureManager().generation()) {
      // The GL context was lost with the texture; render the page again.
      page = {};
      DeferredCall::callLaterIfAlive(m_alive, [this, generation = m_generation] {
        if (generation == m_generation) {
          requestVisiblePages();
        }
      });
    }
    return page.texture;
  }

  void ViewerWindow::requestRender(std::vector<Page>& cache, std::size_t page, std::uint32_t width) {
    cache[page].requestedWidth = width;
    takeJob();
    const std::uint64_t seq = ++m_renderOrdinal;
    m_helper->request(
        {.op = preview::op::Render, .a = renderPage(page), .b = width, .c = kMaxPageHeight},
        [this, &cache, page, width, seq, turn = m_model.turns().of(page), generation = m_generation](const preview::HelperReply& reply) {
          if (generation != m_generation) {
            return;
          }
          endJob();
          // Sent last, so it runs after this reply is stored.
          DeferredCall::callLaterIfAlive(m_alive, [this, generation] {
            if (generation == m_generation) {
              pump();
            }
          });
          // A newer request for this page (a zoom, an edit, a turn) replaces this reply.
          if (page >= cache.size() || cache[page].requestedWidth != width || m_model.turns().of(page) != turn) {
            return;
          }
          const auto& m = reply.msg;
          // Untrusted sizes: rows must fit the stride and the mapping.
          const bool valid = m.op == preview::op::Page && reply.data != nullptr && m.b > 0 && m.c > 0
              && m.b <= kMaxRenderWidth && m.c <= kMaxPageHeight && m.b <= m.d / 4
              && static_cast<std::uint64_t>(m.d) * m.c <= reply.data->bytes().size();
          if (!valid) {
            cache[page].requestedWidth = 0;
            return;
          }
          if (&cache == &m_pages && std::erase_if(m_pendingInk, [&](const PendingInk& ink) {
                return ink.page == page && ink.shownAfter && *ink.shownAfter < seq;
              }) > 0) {
            fillMarks(page);
          }
          Page& slot = cache[page];
          slot.pixels = reply.data;
          slot.width = m.b;
          slot.height = m.c;
          slot.stride = m.d;
          showRender(cache, page);
          if (page == 0 && &cache == &m_pages) {
            kLog.info("shown pdf page 1");
          }
        }
    );
  }

  void ViewerWindow::search(const std::string& query) {
    const bool wasOpen = !m_searchText.empty();
    m_searchText = capQuery(query);
    // The old query's rows go in place; the list refills as the scan runs.
    for (const ResultRow& r : m_resultRows) {
      (void)m_resultList->removeChild(r.row);
    }
    m_resultRows.clear();
    m_shownHit.reset();
    m_snippets.clear();
    if (wasOpen != !m_searchText.empty()) {
      if (!wasOpen) {
        m_viewBeforeSearch = std::exchange(m_sidebarView, SidebarView::Results);
      } else if (m_sidebarView == SidebarView::Results) {
        m_sidebarView = m_viewBeforeSearch;
      }
      for (Button* arrow : m_searchArrows) {
        if (arrow != nullptr) {
          arrow->setVisible(!wasOpen);
        }
      }
      // The switch gains or loses its Results choice.
      refreshSidebarList();
    }
    // Its own counter: a new search drops the old search's finds and snippets, not the edits, renders or saves in flight.
    m_search.advance();
    if (m_searchText.empty()) {
      m_model.clearSearch();
    } else {
      const float top = m_scroll != nullptr ? m_scroll->scrollOffset() : m_scrollOffset;
      const auto page = m_model.pageAt(top + 1.0F);
      const float y = m_model.pageCount() ? (top - m_model.pageBox(page).y0) / m_model.zoom() : 0.0F;
      m_model.startSearch(m_searchText, page, y);
      // With a find of the old search in flight, its reply starts the new scan.
      scanNext();
    }
    refreshMarks();
  }

  void ViewerWindow::scanNext() {
    const auto page = m_model.nextPageToScan();
    if (!page || !m_helper || m_scanPending) {
      return;
    }
    m_scanPending = true;
    const std::string& q = m_searchText;
    m_helper->request(
        {.op = preview::op::Find, .a = static_cast<std::uint32_t>(*page)},
        std::vector<std::uint8_t>(q.begin(), q.end()),
        [this, page = *page, generation = m_generation, search = m_search.ticket()](const preview::HelperReply& reply) {
          if (generation != m_generation) {
            return;
          }
          m_scanPending = false;
          if (!m_search.current(search)) {
            scanNext();
            return;
          }
          std::vector<RectF> hits;
          if (reply.msg.op == preview::op::FindReply && reply.msg.b > 0 && reply.data != nullptr
              && reply.data->bytes().size() >= static_cast<std::size_t>(reply.msg.b) * sizeof(RectF)) {
            hits = readRects(reply.data->bytes().data(), reply.msg.b);
            for (RectF& hit : hits) {
              hit = fromFile(page, hit);
            }
          }
          m_model.setHits(page, std::move(hits));
          if (m_model.selectInitialHit()) {
            showCurrentHit();
          }
          if (m_model.searchDone()) {
            kLog.info("search \"{}\" {}", Private{m_searchText}, countText());
          }
          scanNext();
          refreshMarks();
        }
    );
  }

  void ViewerWindow::showCurrentHit() {
    const auto hit = m_model.currentHit();
    if (!hit || m_scroll == nullptr) {
      return;
    }
    const RectF box = m_model.pageBox(hit->page);
    const RectF r = m_model.hits(hit->page)[hit->index];
    const float y = box.y0 + r.y0 * m_model.zoom();
    const float top = m_scroll->scrollTarget();
    if (y < top || y > top + m_scroll->height() - 40.0F) {
      m_scroll->glideTo(y - m_scroll->height() / 3.0F);
    }
    kLog.info("shown hit page {}", hit->page + 1);
  }

  void ViewerWindow::moveHit(bool forward) {
    if (forward ? m_model.nextHit(targetPage()) : m_model.previousHit(targetPage())) {
      showCurrentHit();
      refreshMarks();
    }
  }

  void ViewerWindow::beginSelect(std::size_t page, float x, float y) {
    m_selection = Selection{.page = page, .x0 = x, .y0 = y, .x1 = x, .y1 = y};
    m_selecting = true;
  }

  void ViewerWindow::updateSelect(float x, float y) {
    if (!m_selection) {
      return;
    }
    m_selection->x1 = x;
    m_selection->y1 = y;
    requestSelect();
  }

  void ViewerWindow::requestSelect() {
    if (m_selection && readsText(m_selection->page)) {
      selectRead();
      return;
    }
    // One select in flight; a newer drag position waits for it and goes next.
    if (m_selectPending) {
      m_selectDirty = true;
      return;
    }
    if (!m_selection || !m_helper) {
      return;
    }
    m_selectPending = true;
    m_selectDirty = false;
    const Selection& s = *m_selection;
    m_helper->request(
        {.op = preview::op::Select, .a = static_cast<std::uint32_t>(s.page), .b = s.unit},
        areaPayload(toFile(s.page, {s.x0, s.y0, s.x1, s.y1})),
        [this, page = s.page, generation = m_generation](const preview::HelperReply& reply) {
          if (generation != m_generation) {
            return;
          }
          m_selectPending = false;
          if (m_selection && !readsText(m_selection->page) && reply.msg.op == preview::op::SelectReply) {
            const std::size_t count = reply.msg.b;
            const std::size_t length = reply.msg.a;
            const auto bytes = reply.data != nullptr ? reply.data->bytes() : std::span<const std::uint8_t>{};
            if (count * sizeof(RectF) + length <= bytes.size()) {
              m_selection->rects = readRects(bytes.data(), count);
              for (RectF& r : m_selection->rects) {
                r = fromFile(page, r);
              }
              m_selection->text.assign(reinterpret_cast<const char*>(bytes.data()) + count * sizeof(RectF), length);
            } else {
              m_selection->rects.clear();
              m_selection->text.clear();
            }
            fillMarks(m_selection->page);
            m_window.invalidate();
          }
          if (m_selectDirty) {
            requestSelect();
          } else if (m_highlightOnSelect && !m_selecting && m_selection) {
            m_highlightOnSelect = false;
            highlightSelection();
          }
        }
    );
  }

  void ViewerWindow::highlightSelection() {
    if (m_selection && !m_selection->rects.empty()) {
      std::vector<RectF> rects;
      for (const RectF& r : m_selection->rects) {
        rects.push_back(toFile(m_selection->page, r));
      }
      addAnnotation(m_selection->page, preview::kAnnotHighlight, highlighter().rgb, annot::highlightBody(rects));
    }
    m_selection.reset();
  }

  const HighlightColor& ViewerWindow::highlighter() const {
    return highlightColor(m_state.get<std::string>("/viewer/highlighter", std::string(kHighlightColors.front().name)));
  }

  void ViewerWindow::setHighlighter(const HighlightColor& color) {
    m_state.set("/viewer/highlighter", std::string(color.name));
    syncHighlighters();
  }

  namespace {
    // Menu ids past the menus' own rows.
    constexpr std::int32_t kHighlightEntries = 100; // a colour for the selection
    constexpr std::int32_t kMarkEntries = 200;      // a colour for the mark
    constexpr std::int32_t kRemoveMark = 300;

    ContextMenuControlEntry colorRow(std::int32_t first, std::uint32_t current) {
      ContextMenuControlEntry row{.label = i18n::tr("viewer.marks.color")};
      for (std::size_t i = 0; i < kHighlightColors.size(); ++i) {
        const std::uint32_t rgb = kHighlightColors[i].rgb;
        row.dots.push_back({.id = first + static_cast<std::int32_t>(i), .color = fixedColorSpec(rgbHex(rgb)),
                            .selected = rgb == current});
      }
      return row;
    }

    // The colour a row's dot stands for; null for another id.
    const HighlightColor* pickedColor(std::int32_t id, std::int32_t first) {
      const auto at = static_cast<std::size_t>(id - first);
      return id >= first && at < kHighlightColors.size() ? &kHighlightColors[at] : nullptr;
    }
  } // namespace

  void ViewerWindow::addMarkEntries(std::vector<ContextMenuControlEntry>& entries, const Mark& mark) const {
    const char* remove = "viewer.marks.remove";
    switch (mark.kind) {
    case preview::kAnnotHighlight:
      entries.push_back(colorRow(kMarkEntries, mark.rgb));
      remove = "viewer.marks.remove-highlight";
      break;
    case preview::kAnnotNote: remove = "viewer.marks.remove-note"; break;
    case preview::kAnnotInk: remove = "viewer.marks.remove-drawing"; break;
    default: break;
    }
    entries.push_back({.id = kRemoveMark, .label = i18n::tr(remove)});
  }

  bool ViewerWindow::pickMarkEntry(std::int32_t id, std::size_t page, const Mark& mark) {
    if (id == kRemoveMark) {
      changeMark({.id = mark.id, .page = page, .kind = mark.kind, .change = Edit::Change::Remove});
      return true;
    }
    const HighlightColor* color = pickedColor(id, kMarkEntries);
    if (color == nullptr) {
      return false;
    }
    setHighlighter(*color);
    if (color->rgb != mark.rgb) {
      changeMark({.id = mark.id, .page = page, .kind = mark.kind, .rgb = color->rgb, .change = Edit::Change::Color, .was = mark.rgb});
    }
    return true;
  }

  void ViewerWindow::pageMenu(std::size_t page, const annot::Point& at, float x, float y) {
    if (selectionMenu(page, x, y)) {
      return;
    }
    enum : std::int32_t { kSelectAll = 1, kCopy, kHighlight, kFind, kPrint, kTurnLeft, kTurnRight };
    std::vector<ContextMenuControlEntry> entries;
    const auto add = [&](std::int32_t id, const char* command, std::string label = {}) {
      if (const auto* c = m_window.commands().find(command)) {
        entries.push_back({.id = id, .label = label.empty() ? c->label : std::move(label),
                           .shortcut = c->shortcut ? keyChordDisplayLabel(*c->shortcut) : std::string{}});
      }
    };
    std::string query;
    std::optional<Mark> mark;
    if (const Mark* found = markAt(page, at.x, at.y)) {
      mark = *found;
      addMarkEntries(entries, *mark);
      entries.push_back({.separator = true});
    }
    if (m_selection && !m_selection->text.empty()) {
      query = capQuery(snippetAround(m_selection->text, ""));
      std::string label = query;
      if (g_utf8_strlen(label.c_str(), -1) > 32) {
        label.erase(static_cast<std::size_t>(g_utf8_offset_to_pointer(label.c_str(), 32) - label.c_str()));
        label += "…";
      }
      add(kCopy, "edit.copy");
      entries.push_back({.id = kHighlight, .label = i18n::tr("viewer.tools.highlight"), .enabled = !m_selection->rects.empty()});
      if (!mark && !m_selection->rects.empty()) {
        entries.push_back(colorRow(kHighlightEntries, highlighter().rgb));
      }
      add(kFind, "edit.find", i18n::tr("viewer.commands.search-for", "text", label));
    } else {
      add(kSelectAll, "edit.select-all");
      if (desk::PrintDialog::supported()) {
        add(kPrint, "file.print");
      }
      entries.push_back({.separator = true});
      add(kTurnLeft, "view.turn-left");
      add(kTurnRight, "view.turn-right");
    }
    m_window.openContextMenu(std::move(entries), x, y, [this, alive = std::weak_ptr<bool>(m_alive), query, page, mark,
                                                generation = m_generation](std::int32_t id) {
      if (alive.expired() || generation != m_generation || (mark && pickMarkEntry(id, page, *mark))) {
        return;
      }
      if (const HighlightColor* color = pickedColor(id, kHighlightEntries)) {
        setHighlighter(*color);
        highlightSelection();
        return;
      }
      switch (id) {
      case kSelectAll: m_window.commands().run("edit.select-all"); break;
      case kCopy: m_window.commands().run("edit.copy"); break;
      case kPrint: m_window.commands().run("file.print"); break;
      case kHighlight: highlightSelection(); break;
      // The page under the pointer, not the one at the top of the view.
      case kTurnLeft: turnPage(page, -1); break;
      case kTurnRight: turnPage(page, 1); break;
      case kFind:
        m_window.commands().run("edit.find");
        searchFor(query);
        break;
      }
    });
  }

  void ViewerWindow::selectAll() {
    if (m_mode != Mode::Image && (m_mode != Mode::Pdf || m_model.pageCount() == 0)) {
      return;
    }
    const std::size_t page = m_mode == Mode::Image ? 0 : currentPage();
    if (readsText(page)) {
      const PageResult* result = pageText(page);
      if (result == nullptr) {
        return;
      }
      if (const auto range = picture_text::everything(result->lines)) {
        m_selecting = false;
        m_selection = Selection{.page = page};
        showReadSelection(*result, *range);
        refreshSelection(page);
      }
      return;
    }
    const RectF box = m_model.pageBox(page);
    const float zoom = m_model.zoom();
    m_selecting = false;
    m_selection = Selection{.page = page, .x1 = (box.x1 - box.x0) / zoom, .y1 = (box.y1 - box.y0) / zoom};
    requestSelect();
  }

  void ViewerWindow::copySelection() {
    TextClipboard* clipboard = Input::textClipboard();
    if (m_selection && !m_selection->text.empty() && clipboard != nullptr) {
      clipboard->setClipboardText(m_selection->text);
      kLog.info("copied {} bytes", m_selection->text.size());
    }
  }

  void ViewerWindow::copyPath() {
    TextClipboard* clipboard = Input::textClipboard();
    if (!m_path.empty() && clipboard != nullptr) {
      clipboard->setClipboardText(m_path.string());
    }
  }

  void ViewerWindow::showShareMenu(LinkShare* link) {
    if (m_path.empty()) {
      return;
    }
    std::vector<std::string> ids;
    ContextMenuControlEntry share = share::menuEntry(link, ids);
    ids.push_back("file.copy-path");
    share.children.push_back({.id = static_cast<std::int32_t>(ids.size()), .label = i18n::tr("viewer.commands.copy-path")});
    float x = 0.0F;
    float y = 0.0F;
    if (Button* anchor = m_shareButton && m_shareButton->visible() ? m_shareButton : m_zoomLabel) {
      Node::mapToScene(anchor, 0.0F, anchor->height(), x, y);
    }
    m_window.openContextMenu(std::move(share.children), x, y, [window = &m_window, ids, link, path = m_path](std::int32_t id) {
      if (id <= 0 || static_cast<std::size_t>(id) > ids.size()) {
        return;
      }
      const std::string& command = ids[static_cast<std::size_t>(id) - 1];
      kLog.info("share {}", command);
      if (command.starts_with("share.device:") && link != nullptr) {
        link->send(command.substr(std::string_view("share.device:").size()), {path},
                   [](const std::string&, const std::string& error) {
                     kLog.info("share result {}", error.empty() ? "sent" : error);
                   });
      } else if (command == "share.email") {
        if (const std::string error = share::sendByEmail({path}); !error.empty()) {
          kLog.warn("{}", error);
        }
      } else {
        window->commands().run(command);
      }
    }, AppWindow::ContextMenuOrigin::Button);
  }

  void ViewerWindow::searchFor(const std::string& query) {
    if (m_searchInput != nullptr) {
      m_searchInput->setValue(query);
    }
    search(query);
  }

  void ViewerWindow::focusSearch() {
    m_window.setSidebarVisible(true);
    if (m_searchInput != nullptr) {
      m_window.input().setFocus(m_searchInput->inputArea());
    }
  }

  void ViewerWindow::zoomIn() {
    if (m_mode == Mode::Image) {
      if (m_photoCanvas != nullptr) {
        m_photoCanvas->zoomBy(1.25F);
      }
    } else {
      zoomTo([this] { m_model.zoomBy(1.25F); });
    }
  }

  void ViewerWindow::zoomOut() {
    if (m_mode == Mode::Image) {
      if (m_photoCanvas != nullptr) {
        m_photoCanvas->zoomBy(0.8F);
      }
    } else {
      zoomTo([this] { m_model.zoomBy(0.8F); });
    }
  }

  void ViewerWindow::zoomFit() {
    if (m_mode == Mode::Image) {
      m_photoPlace.fits = true;
      if (m_photoCanvas != nullptr) {
        m_photoCanvas->pan().fit();
      }
    } else {
      zoomTo([this] { m_model.fitWidth(); });
    }
  }

  void ViewerWindow::zoomActual() {
    if (m_mode == Mode::Image) {
      if (m_photoCanvas != nullptr) {
        m_photoCanvas->zoomTo(1.0F);
      }
    } else {
      zoomTo([this] { m_model.setZoom(1.0F); });
    }
  }

  // The current page fills the view, its top at the top.
  void ViewerWindow::zoomFitPage() {
    if (m_mode == Mode::Image) {
      zoomFit();
      return;
    }
    if (m_mode != Mode::Pdf || m_scroll == nullptr) {
      return;
    }
    const std::size_t page = currentPage();
    const float before = m_model.zoom();
    zoomTo([this] {
      m_model.setViewportHeight(m_scroll->height() - 2.0F * Tokens::componentPagePadding * m_window.uiScale());
      m_model.fitPage();
    });
    if (m_model.zoom() == before) {
      goToPage(page);
    } else {
      const float top = m_model.pageBox(page).y0;
      m_columnY.shift += top - m_scrollOffset;
      m_scrollOffset = top;
    }
  }

  void ViewerWindow::zoomTo(const std::function<void()>& apply, float anchorX, float anchorY) {
    if (m_mode != Mode::Pdf) {
      return;
    }
    const float before = m_model.zoom();
    if (relayoutColumn(apply, m_hscroll != nullptr ? m_hscroll->width() : 0.0F, anchorX, anchorY) && m_model.zoom() != before) {
      refreshZoom();
      rebuild(kPages);
    }
    saveViewState(); // also a fit change at the same zoom
  }

  void ViewerWindow::resizePane(float width) {
    if (m_mode == Mode::Pdf) {
      relayoutColumn([this, width] { m_model.setViewportWidth(pagesWidth(width)); }, width, -1.0F, -1.0F);
    }
    rebuild(kPages);
  }

  // The pages render again for the new geometry; the new column takes over the picture on screen and springs to its place.
  bool ViewerWindow::relayoutColumn(const std::function<void()>& apply, float viewWidth, float anchorX, float anchorY) {
    const float before = m_model.zoom();
    float ax = 0.0F;
    float ay = 0.0F;
    std::size_t page = 0;
    RectF box0;
    const bool laidOut = m_scroll != nullptr && m_hscroll != nullptr;
    if (laidOut) {
      const float pad = Tokens::componentPagePadding * m_window.uiScale();
      ax = (anchorX < 0.0F ? m_scroll->width() / 2.0F : anchorX) - pad;
      ay = (anchorY < 0.0F ? m_scroll->height() / 2.0F : anchorY) - pad;
      m_columnX.scroll = m_hOffset;
      m_columnY.scroll = m_scrollOffset;
      page = m_model.pageAt(m_columnY.pointAt(ay, m_columnScale));
      box0 = m_model.pageBox(page);
    }
    apply();
    const float after = m_model.zoom();
    if (after <= 0.0F || before <= 0.0F) {
      return false;
    }
    if (laidOut) {
      const RectF box1 = m_model.pageBox(page);
      if (before == after && box0.x0 == box1.x0) {
        return true;
      }
      const float f = after / before;
      const float pad = 2.0F * Tokens::componentPagePadding * m_window.uiScale();
      holdColumn();
      m_columnX.relayout(box0.x0, box1.x0, f, ax, std::max(0.0F, m_model.contentWidth() - (viewWidth - pad)),
                         m_columnScale, m_columnScaleSpeed);
      m_columnY.relayout(box0.y0, box1.y0, f, ay, std::max(0.0F, m_model.contentHeight() - (m_scroll->height() - pad)),
                         m_columnScale, m_columnScaleSpeed);
      m_columnScale /= f;
      m_columnScaleSpeed /= f;
      m_hOffset = m_columnX.scroll;
      m_scrollOffset = m_columnY.scroll;
      m_columnSettles = true;
    }
    return true;
  }

  // Stops the column where it is on screen and keeps its speed for the next spring.
  void ViewerWindow::holdColumn() {
    if (m_columnSettles) {
      return; // no spring runs until the new column is built
    }
    AnimationManager& animations = m_window.animations();
    m_columnScaleSpeed = animations.velocity(m_columnAnims[0]);
    m_columnX.speed = animations.velocity(m_columnAnims[1]);
    m_columnY.speed = animations.velocity(m_columnAnims[2]);
    for (AnimationManager::Id& id : m_columnAnims) {
      animations.cancel(std::exchange(id, 0));
    }
  }

  void ViewerWindow::settleColumn() {
    // The scale rests once it moves nothing in the view by half a pixel.
    Threshold scale;
    scale.value = 0.5F / std::max({1.0F, m_areaWidth, m_areaHeight});
    const auto settle = [this](std::size_t i, float& value, float rest, float& speed, Threshold unit) {
      m_columnAnims[i] = m_window.animations().animateSpatial(
          value, rest, Style::spring(Tokens::springMove),
          [this, &value](float now) {
            value = now;
            showColumn();
          },
          {}, nullptr, std::exchange(speed, 0.0F), unit);
    };
    settle(0, m_columnScale, 1.0F, m_columnScaleSpeed, scale);
    settle(1, m_columnX.shift, 0.0F, m_columnX.speed, Unit::Px);
    settle(2, m_columnY.shift, 0.0F, m_columnY.speed, Unit::Px);
  }

  void ViewerWindow::showColumn() {
    if (m_column == nullptr || m_columnSettles) {
      return;
    }
    m_column->setTransformOrigin(m_columnX.origin, m_columnY.origin);
    m_column->setScale(m_columnScale);
    m_column->setTranslation(m_columnX.shift, m_columnY.shift);
    m_window.invalidate();
    textMoved();
  }

  void ViewerWindow::resetColumn() {
    for (AnimationManager::Id& id : m_columnAnims) {
      m_window.animations().cancel(std::exchange(id, 0));
    }
    m_columnX = {};
    m_columnY = {};
    m_columnScale = 1.0F;
    m_columnScaleSpeed = 0.0F;
    m_columnSettles = false;
    m_pinchScale.reset();
  }

  void ViewerWindow::pinch(const InputArea::PinchData& data) {
    if (m_scroll == nullptr || m_hscroll == nullptr || m_column == nullptr) {
      return;
    }
    using Phase = InputArea::PinchData::Phase;
    const float pad = Tokens::componentPagePadding * m_window.uiScale();
    if (data.phase == Phase::Begin) {
      holdColumn();
      m_pinchScale = m_columnScale;
      m_pinchX = data.localX;
      m_pinchY = data.localY;
      m_columnX.scroll = m_hOffset;
      m_columnY.scroll = m_scrollOffset;
      m_columnX.grip(m_pinchX - pad, m_columnScale);
      m_columnY.grip(m_pinchY - pad, m_columnScale);
      m_columnX.speed = m_columnY.speed = m_columnScaleSpeed = 0.0F;
      return;
    }
    if (!m_pinchScale) {
      return;
    }
    if (data.phase == Phase::End) {
      m_pinchScale.reset();
      const float before = m_model.zoom();
      if (!data.cancelled) {
        zoomTo([this] { m_model.zoomBy(m_columnScale); }, m_pinchX, m_pinchY);
      }
      if (m_model.zoom() == before && !m_columnSettles) {
        settleColumn();
      }
      return;
    }
    // Scaling the laid-out column follows the fingers every frame; the pages render again once, at the end.
    m_columnScale = std::clamp(*m_pinchScale * static_cast<float>(data.scale), DocumentModel::kMinZoom / m_model.zoom(),
                               DocumentModel::kMaxZoom / m_model.zoom());
    showColumn();
  }

  bool ViewerWindow::wheelZoom(const InputArea::PointerData& data) {
    if ((m_loop.wayland().keyboardModifiers() & KeyMod::Ctrl) == 0 || data.axis != PointerAxis::Vertical) {
      return false;
    }
    // One wheel notch (value 15) zooms by 10 %; a touchpad scales in proportion.
    const float factor = std::pow(1.1F, -static_cast<float>(data.axisValue) / 15.0F);
    if (m_mode == Mode::Image) {
      m_photoCanvas->zoomBy(factor);
    } else {
      zoomTo([this, factor] { m_model.zoomBy(factor); }, data.localX, data.localY);
    }
    return true;
  }

  void ViewerWindow::toggleSidebar() { m_window.toggleSidebar(); }

  bool ViewerWindow::onKey(const KeyboardEvent& event) {
    if (!event.pressed) {
      return false;
    }
    const bool shift = (event.modifiers & KeyMod::Shift) != 0;
    switch (event.sym) {
    case XKB_KEY_Left:
    case XKB_KEY_Page_Up:
      step(-1);
      return true;
    case XKB_KEY_Right:
    case XKB_KEY_Page_Down:
      step(1);
      return true;
    case XKB_KEY_Home:
    case XKB_KEY_End:
      if (m_mode == Mode::Pdf && m_scroll != nullptr && m_model.pageCount() > 0) {
        m_scroll->glideTo(event.sym == XKB_KEY_Home ? 0.0F : m_model.pageBox(m_model.pageCount() - 1).y0);
        onScroll();
        return true;
      }
      return false;
    case XKB_KEY_F3:
    case XKB_KEY_Return:
      if (!m_searchText.empty()) {
        moveHit(!shift);
        return true;
      }
      return false;
    case XKB_KEY_Escape:
      if (m_comment) {
        closeComment();
        return true;
      }
      if (m_stamp) {
        const std::size_t page = m_stamp->page;
        m_stamp.reset();
        fillMarks(page);
        m_window.invalidate();
        return true;
      }
      if (m_signing || m_pendingNote) {
        endNote();
        m_pendingSign.reset();
        if (std::exchange(m_signing, false)) {
          rebuild(kPages);
        }
        return true;
      }
      if (!m_searchText.empty()) {
        if (m_searchInput != nullptr) {
          m_searchInput->setValue("");
        }
        search("");
        return true;
      }
      clearSelection();
      return true;
    default:
      return false;
    }
  }

  void ViewerWindow::forgetNodes() {
    m_scroll = nullptr;
    m_hscroll = nullptr;
    m_column = nullptr;
    if (m_pendingNote) {
      m_pendingNote->field = nullptr;
    }
    m_noteCard = nullptr;
    m_commentCard = nullptr;
    m_unlockPane = nullptr;
    m_password = nullptr;
    m_window.animations().cancel(m_arrowFade);
    m_arrowFade = 0;
    m_photoCanvas = nullptr;
    m_photoArrows = nullptr;
    m_photoPrev = m_photoNext = nullptr;
    m_photoNode = nullptr;
    m_photoMarks = m_photoHits = nullptr;
    m_photoLines.clear();
    m_textButton = nullptr;
    m_pan.reset();
    for (auto& [key, tile] : m_tiles) {
      tile.node = nullptr;
    }
    m_tileLayers.assign(m_pages.size(), nullptr);
    m_pageImages.assign(m_pages.size(), nullptr);
    m_markLayers.assign(m_pages.size(), nullptr);
  }

  void ViewerWindow::forgetCaption() {
    m_pageInput = nullptr;
    m_zoomLabel = nullptr;
    m_zoomOut = m_zoomIn = nullptr;
    m_shareButton = nullptr;
    m_printButton = nullptr;
    m_viewButton = nullptr;
    m_findButton = nullptr;
    m_toolSwitch = nullptr;
    m_toolButton = nullptr;
    m_highlighters = nullptr;
    m_highlighterRings = {};
  }

  void ViewerWindow::forgetSidebar() {
    m_searchInput = nullptr;
    m_searchArrows = {};
    m_sidebarColumn = nullptr;
    m_viewSwitch = nullptr;
    m_listNode = nullptr;
    forgetLists();
  }

  void ViewerWindow::forgetLists() {
    m_thumbScroll = nullptr;
    m_outlineList = nullptr;
    m_outlineRows.clear();
    m_thumbImages.assign(m_thumbs.size(), nullptr);
    m_thumbFrames.assign(m_thumbs.size(), nullptr);
    m_resultRows.clear();
    m_resultList = nullptr;
    m_resultCount = nullptr;
    m_shownHit.reset();
  }

  std::unique_ptr<Node> ViewerWindow::build(Renderer& renderer, float width, float height) {
    for (TextureHandle& texture : m_dropped) {
      renderer.textureManager().unload(texture);
    }
    m_dropped.clear();
    forgetNodes();
    m_areaWidth = width;
    m_areaHeight = height;
    // The caption can precede content, so publish the scale after the pane receives its actual size.
    if (m_mode == Mode::Pdf) {
      m_model.setViewportWidth(pagesWidth(width));
      refreshZoom();
    }
    auto root = ui::column({.align = FlexAlign::Stretch, .width = width, .height = height});
    switch (m_mode) {
    case Mode::Empty:
      root->addChild(buildMessage(i18n::tr("viewer.empty.title"), i18n::tr("viewer.empty.caption")));
      break;
    case Mode::Loading:
      root->addChild(ui::node({.flexGrow = 1.0F}));
      break;
    case Mode::Locked:
      m_unlockPane = root.get();
      root->addChild(buildMessage(i18n::tr("viewer.locked.title"),
                                  i18n::tr("viewer.locked.caption", "name", m_path.filename().string())));
      break;
    case Mode::Error:
      root->addChild(buildMessage(i18n::tr("viewer.errors.file-open"), m_error));
      break;
    case Mode::Image:
      root->addChild(buildPhoto(renderer));
      break;
    case Mode::Pdf: {
      if (m_signing) {
        root->addChild(buildSignaturePad(renderer));
        break;
      }
      root->addChild(buildPages(renderer));
      break;
    }
    }
    m_onScreen = true;
    if (m_mode == Mode::Image || (m_mode == Mode::Pdf && !m_signing)) {
      addTextButton(renderer, *root);
    }
    DeferredCall::callLaterIfAlive(m_alive, [this, generation = m_generation] {
      if (generation == m_generation) {
        requestVisiblePages();
        updateTextShown();
      }
    });
    return root;
  }

  void ViewerWindow::layoutPhoto() {
    m_photoCanvas->layoutPicture(m_photo.width, m_photo.height, Style::spaceLg * m_window.uiScale());
    const float fit = m_photoCanvas->pan().fitScale();
    m_photoCanvas->pan().setLimits(std::min(fit, DocumentModel::kMinZoom), std::max(fit, DocumentModel::kMaxZoom));
  }

  void ViewerWindow::showPhotoArrows(bool show) {
    if (m_photoArrows == nullptr) {
      return;
    }
    m_arrowFade = m_window.animations().drive(
        m_arrowFade, m_photoArrows->opacity(), show ? 1.0F : 0.0F, Style::spring(Tokens::springFade),
        [this](float opacity) {
          if (m_photoArrows != nullptr) {
            m_photoArrows->setOpacity(opacity);
            m_window.invalidate();
          }
        }, [this] { m_arrowFade = 0; });
  }

  void ViewerWindow::placePhoto(const ZoomPan::Box& box) {
    if (m_photoNode == nullptr || m_photoCanvas == nullptr) {
      return;
    }
    const bool moved = m_photoNode->x() != box.x || m_photoNode->y() != box.y || m_photoNode->width() != box.width;
    m_photoNode->setPosition(box.x, box.y);
    m_photoNode->setFrameSize(box.width, box.height);
    m_photoPlace = m_photoCanvas->pan().place();
    refreshZoom();
    if (moved) {
      m_photoPanned = true;
      textMoved();
    }
    if (m_photoHits != nullptr) {
      // A pan only carries the layers along; a new size places each line again.
      if (m_photoHits->width() != box.width) {
        placePhotoText();
        markPhotoText();
      } else {
        m_photoMarks->setPosition(box.x, box.y);
        m_photoHits->setPosition(box.x, box.y);
      }
    }
    m_window.invalidate();
  }

  // A split sizes the holder, not its child. Resize the unlock form itself rather than replacing
  // the focused password field or copying its contents into document state.
  void ViewerWindow::resizeUnlock(float width, float height) {
    if (m_mode != Mode::Locked || m_unlockPane == nullptr || m_password == nullptr ||
        (m_areaWidth == width && m_areaHeight == height)) {
      return;
    }
    m_areaWidth = width;
    m_areaHeight = height;
    m_unlockPane->setSize(width, height);
    Node* row = m_password->parent();
    row->setSize(std::min(Tokens::componentEmptyMaxWidth * m_window.uiScale(), width), row->height());
  }

  void ViewerWindow::placePhotoArrows() {
    if (m_photoArrows == nullptr) {
      return;
    }
    const float s = m_window.uiScale();
    const float pad = Style::spaceLg * s;
    const float size = Tokens::sizeControlL * s;
    if (m_photoPrev != nullptr) {
      m_photoPrev->setPosition(pad, (m_areaHeight - size) / 2.0F);
    }
    if (m_photoNext != nullptr) {
      m_photoNext->setPosition(m_areaWidth - size - pad, (m_areaHeight - size) / 2.0F);
    }
  }

  void ViewerWindow::followSize(float width, float height) {
    if (m_photoCanvas == nullptr || (width == m_areaWidth && height == m_areaHeight)) {
      return;
    }
    m_areaWidth = width;
    m_areaHeight = height;
    m_photoCanvas->setSize(width, height);
    placePhotoArrows();
    placeTextButton();
    layoutPhoto();
  }

  bool ViewerWindow::showWidth(float width) {
    if (m_photoCanvas == nullptr) {
      return false;
    }
    if (width != m_areaWidth || width != m_photoCanvas->width()) {
      m_areaWidth = width;
      m_photoCanvas->setFrameSize(width, m_areaHeight);
      placePhotoArrows();
      placeTextButton();
      layoutPhoto();
    }
    return true;
  }

  std::unique_ptr<Node> ViewerWindow::buildPhoto(Renderer& renderer) {
    auto canvas = std::make_unique<ZoomArea>([this](const ZoomPan::Box& box) { placePhoto(box); });
    canvas->setSize(m_areaWidth, m_areaHeight);
    canvas->setClipChildren(true);
    canvas->setWheelStep(Tokens::sizeRow * m_window.uiScale());
    canvas->setOnHover([this](bool inside) { showPhotoArrows(inside); });
    canvas->setOnScroll([this](const InputArea::PointerData& d) { return wheelZoom(d); });
    m_photoCanvas = canvas.get();
    canvas->pan().setPlace(m_photoPlace);
    auto image = ui::image({.fit = ImageFit::Stretch});
    image->setParticipatesInLayout(false);
    if (const TextureHandle texture = photoTexture(renderer); texture.valid()) {
      image->setExternalTexture(renderer, texture);
    }
    m_photoNode = image.get();
    canvas->addChild(std::move(image));
    addPhotoText(*canvas);
    layoutPhoto();
    m_photoPanned = false;
    if (m_folder.size() > 1) {
      const float s = m_window.uiScale();
      const float size = Tokens::sizeControlL * s;
      // No size of its own: a layer over the photo would take the presses meant for its text.
      auto arrows = ui::node({.opacity = 0.0F, .participatesInLayout = false});
      m_photoArrows = arrows.get();
      for (const int stepBy : {-1, 1}) {
        const bool prev = stepBy < 0;
        if (prev ? m_folderIndex == 0 : m_folderIndex + 1 >= m_folder.size()) {
          continue;
        }
        auto button = ui::button({.glyph = std::string(prev ? "chevron-left" : "chevron-right"),
                                  .glyphSize = Tokens::sizeSymbolL * s, .variant = ButtonVariant::Default,
                                  .customPalette = photoButtonPalette(),
                                  .tooltip = i18n::tr(prev ? "viewer.photo.previous" : "viewer.photo.next"),
                                  .radius = Style::scaledRadius(Tokens::radiusR20, s), .width = size, .height = size,
                                  .participatesInLayout = false, .onClick = [this, stepBy] { step(stepBy); },
                                  .onEnter = [this] { showPhotoArrows(true); },
                                  .onLeave = [this] { showPhotoArrows(false); }});
        (prev ? m_photoPrev : m_photoNext) = arrows->addChild(std::move(button));
      }
      canvas->addChild(std::move(arrows));
      placePhotoArrows();
    }
    return canvas;
  }

  std::string ViewerWindow::zoomText() const {
    const float scale = m_mode == Mode::Image ? m_photoPlace.scale : m_model.zoom();
    return std::format("{}%", std::lround(scale * 100.0F));
  }

  void ViewerWindow::refreshZoom() {
    if (m_zoomLabel != nullptr) {
      m_zoomLabel->setText(zoomText());
    }
  }

  void ViewerWindow::fitCaption(Renderer& renderer, Node& caption, float available) {
    if (!m_zoomOut || !m_zoomIn || !m_shareButton) {
      return;
    }
    const float s = m_window.uiScale();
    const float reserve = 12.0F * Style::fontSizeCaption * 0.6F * s;
    const float buttons = 2.0F * Tokens::sizeControlS * s;
    const float extras = (1.0F + (m_printButton != nullptr ? 1.0F : 0.0F) + (m_viewButton != nullptr ? 1.0F : 0.0F)) * (Tokens::sizeControlM + Tokens::spaceP8) * s;
    // The highlighter's colours take their room first: they are what the tool in hand needs.
    const bool highlights = m_highlighters != nullptr && m_tool == Tool::Highlight;
    const float colors = (static_cast<float>(kHighlightColors.size()) * Tokens::sizeControlS + Tokens::spaceP8) * s;
    const float full = caption.measure(renderer, {}).width + (m_zoomOut->visible() ? 0.0F : buttons)
        + (highlights && !m_highlighters->visible() ? colors : 0.0F)
        + (m_shareButton->visible() ? 0.0F : extras);
    const float budget = available - reserve;
    m_zoomOut->setVisible(full <= budget);
    m_zoomIn->setVisible(full <= budget);
    m_shareButton->setVisible(full - buttons <= budget);
    for (Button* button : {m_viewButton, m_printButton}) {
      if (button != nullptr) {
        button->setVisible(m_shareButton->visible());
      }
    }
    if (m_highlighters != nullptr) {
      // A pane too narrow even without the other buttons: the colours stay in the menu of a highlight.
      m_highlighters->setVisible(highlights && full - buttons - extras <= budget);
    }
  }

  void ViewerWindow::zoomMenu() {
    if (!m_zoomLabel || !m_zoomOut || m_zoomOut->visible()) {
      zoomFit();
      return;
    }
    std::vector<ContextMenuControlEntry> entries;
    const auto add = [&](std::int32_t id, const char* command) {
      if (const auto* c = m_window.commands().find(command)) {
        entries.push_back({.id = id, .label = c->label,
                           .shortcut = c->shortcut ? keyChordDisplayLabel(*c->shortcut) : std::string{}});
      }
    };
    add(1, "view.zoom-out");
    add(2, "view.zoom-fit");
    add(3, "view.zoom-in");
    if (m_shareButton && !m_shareButton->visible()) {
      if (m_viewButton != nullptr) {
        add(6, "view.page-view");
      }
      if (m_printButton != nullptr) {
        add(5, "file.print");
      }
      add(4, "file.share");
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(m_zoomLabel, 0.0F, m_zoomLabel->height(), x, y);
    m_window.openContextMenu(std::move(entries), x, y, [window = &m_window](std::int32_t id) {
      switch (id) {
      case 1: window->commands().run("view.zoom-out"); break;
      case 2: window->commands().run("view.zoom-fit"); break;
      case 3: window->commands().run("view.zoom-in"); break;
      case 4: window->commands().run("file.share"); break;
      case 5: window->commands().run("file.print"); break;
      case 6: window->commands().run("view.page-view"); break;
      }
    }, AppWindow::ContextMenuOrigin::Button);
  }

  std::unique_ptr<Node> ViewerWindow::buildCaption() {
    forgetCaption();
    const float s = m_window.uiScale();
    auto bar = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    const auto footnote = [s](std::string text) {
      return ui::label({.text = std::move(text), .fontSize = Style::fontSizeCaption * s,
                        .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1});
    };
    if (m_mode == Mode::Image && m_folder.size() > 1) {
      bar->addChild(footnote(i18n::tr("viewer.photo.position", "current", m_folderIndex + 1, "total", m_folder.size())));
    }
    const auto addShare = [&] {
      bar->addChild(ui::button({.out = &m_shareButton, .glyph = std::string("share"), .glyphSize = Tokens::sizeSymbol * s,
                                .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("desk.share.title"),
                                .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = Tokens::sizeControlM * s,
                                .height = Tokens::sizeControlM * s,
                                .onClick = [this] { m_window.commands().run("file.share"); }}));
    };
    if (m_mode != Mode::Pdf && m_mode != Mode::Image) {
      return bar;
    }
    if (m_mode == Mode::Pdf) {
      auto page = ui::input({
          .value = std::to_string(m_model.pageAt(m_scrollOffset + 1.0F) + 1),
          .fontSize = Style::fontSizeCaption * s,
          .textAlign = TextAlign::Center,
          .width = 56.0F * s,
          .onSubmit =
              [this](const std::string& text) {
                std::size_t number = 0;
                const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), number);
                if (ec == std::errc{} && end == text.data() + text.size() && number > 0) {
                  goToPage(number - 1);
                }
                m_pageInput->setValue(std::to_string(targetPage() + 1));
              },
          .onFocusLoss =
              [this] {
                if (m_pageInput != nullptr) { // null when the caption with the field left the scene
                  m_pageInput->setValue(std::to_string(currentPage() + 1));
                }
              },
      });
      page->inputArea()->setTabFocusKey("page");
      m_pageInput = page.get();
      bar->addChild(std::move(page));
      bar->addChild(footnote(std::format("/ {}", m_model.pageCount())));
    }
    const float small = Tokens::sizeControlS * s;
    auto zoom = ui::row({.align = FlexAlign::Center, .fill = colorSpecFromRole(ColorRole::Fill1),
                         .radius = Style::scaledRadius(Tokens::radiusR8, s)});
    const auto zoomButton = [&](Button** button, const char* glyph, const std::string& tip, void (ViewerWindow::*run)()) {
      zoom->addChild(ui::button({.out = button, .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbolInline * s,
                                 .variant = ButtonVariant::Ghost, .tooltip = std::string(tip),
                                 .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = small, .height = small,
                                 .onClick = [this, run] { (this->*run)(); }}));
    };
    zoomButton(&m_zoomOut, "minus", i18n::tr("viewer.commands.zoom-out"), &ViewerWindow::zoomOut);
    zoom->addChild(ui::button({.out = &m_zoomLabel, .text = zoomText(),
                               .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.commands.zoom-fit"),
                               .radius = Style::scaledRadius(Tokens::radiusR8, s), .height = small,
                               .onClick = [this] { zoomMenu(); }}));
    zoomButton(&m_zoomIn, "plus", i18n::tr("viewer.commands.zoom-in"), &ViewerWindow::zoomIn);
    bar->addChild(std::move(zoom));
    if (m_mode == Mode::Image) {
      addShare();
      return bar;
    }
    bar->addChild(ui::row({.flexGrow = 1.0F}));
    // A split pane has room for one tool button: it shows the current tool and opens the others as a menu.
    if (m_window.contentCards()) {
      bar->addChild(ui::button({.out = &m_toolButton, .glyph = std::string(kTools[static_cast<std::size_t>(m_tool)].first),
                                .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost,
                                .tooltip = i18n::tr(kTools[static_cast<std::size_t>(m_tool)].second),
                                .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = small, .height = small}));
      m_toolButton->setOnClick([this, tool = m_toolButton] {
        std::vector<ContextMenuControlEntry> entries;
        for (std::size_t i = 0; i < kTools.size(); ++i) {
          entries.push_back({.id = static_cast<std::int32_t>(i), .label = i18n::tr(kTools[i].second), .radio = true,
                             .toggleState = i == static_cast<std::size_t>(m_tool) ? 1 : 0});
        }
        float x = 0.0F;
        float y = 0.0F;
        Node::absolutePosition(tool, x, y);
        entries.push_back(colorRow(kHighlightEntries, highlighter().rgb));
        m_window.openContextMenu(std::move(entries), x, y + tool->height(),
                                 [this](std::int32_t id) {
                                   if (const HighlightColor* color = pickedColor(id, kHighlightEntries)) {
                                     setHighlighter(*color);
                                     setTool(Tool::Highlight);
                                   } else {
                                     setTool(static_cast<Tool>(id));
                                   }
                                 }, AppWindow::ContextMenuOrigin::Button);
      });
    } else {
      bar->addChild(buildHighlighters());
      std::vector<ui::SegmentedOption> options;
      for (const auto& [glyph, tip] : kTools) {
        options.push_back({.glyph = glyph, .tooltip = i18n::tr(tip)});
      }
      bar->addChild(ui::segmented({.out = &m_toolSwitch,
                                   .options = std::move(options),
                                   .selectedIndex = static_cast<std::size_t>(m_tool),
                                   .compact = true,
                                   .onChange = [this](std::size_t i) { setTool(static_cast<Tool>(i)); }}));
    }
    bar->addChild(ui::button({.out = &m_viewButton, .glyph = std::string("eye"), .glyphSize = Tokens::sizeSymbol * s,
                              .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.commands.page-view"),
                              .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = Tokens::sizeControlM * s,
                              .height = Tokens::sizeControlM * s,
                              .onClick = [this] { m_window.commands().run("view.page-view"); }}));
    m_viewButton->setHoveredVisual(m_window.popoverOpen()); // Pages and Paper is the Viewer's one popover
    if (desk::PrintDialog::supported()) {
      bar->addChild(ui::button({.out = &m_printButton, .glyph = std::string("printer"), .glyphSize = Tokens::sizeSymbol * s,
                                .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.commands.print"),
                                .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = Tokens::sizeControlM * s,
                                .height = Tokens::sizeControlM * s,
                                .onClick = [this] { m_window.commands().run("file.print"); }}));
    }
    addShare();
    bar->addChild(ui::button({.out = &m_findButton, .glyph = std::string("search"), .glyphSize = Tokens::sizeSymbol * s,
                              .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.commands.find"),
                              .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = Tokens::sizeControlM * s,
                              .height = Tokens::sizeControlM * s, .onClick = [this] { focusSearch(); }}));
    syncFindButton();
    return bar;
  }

  std::unique_ptr<Node> ViewerWindow::buildHighlighters() {
    const float s = m_window.uiScale();
    const float cell = Tokens::sizeControlS * s;
    const float side = 14.0F * s;
    const float ringSide = side + 6.0F * s;
    auto row = ui::row({.align = FlexAlign::Center});
    for (std::size_t i = 0; i < kHighlightColors.size(); ++i) {
      const HighlightColor& color = kHighlightColors[i];
      auto button = ui::button({.variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.marks." + std::string(color.name)),
                                .radius = cell / 2.0F, .width = cell, .height = cell,
                                .onClick = [this, i] { setHighlighter(kHighlightColors[i]); }});
      const auto place = [&](std::unique_ptr<Node> node, float size) {
        node->setParticipatesInLayout(false);
        node->setPosition((cell - size) / 2.0F, (cell - size) / 2.0F);
        return button->addChild(std::move(node));
      };
      m_highlighterRings[i] = place(ui::box({.border = colorSpecFromRole(ColorRole::Label1), .borderWidth = 1.5F * s,
                                             .radius = ringSide / 2.0F, .width = ringSide, .height = ringSide}), ringSide);
      place(ui::box({.fill = fixedColorSpec(rgbHex(color.rgb)), .radius = side / 2.0F, .width = side, .height = side}), side);
      row->addChild(std::move(button));
    }
    row->setVisible(m_tool == Tool::Highlight);
    m_highlighters = row.get();
    syncHighlighters();
    return row;
  }

  void ViewerWindow::syncHighlighters() {
    const HighlightColor& now = highlighter();
    for (std::size_t i = 0; i < m_highlighterRings.size(); ++i) {
      if (m_highlighterRings[i] != nullptr) {
        m_highlighterRings[i]->setVisible(kHighlightColors[i].name == now.name);
      }
    }
    m_window.invalidate();
  }

  void ViewerWindow::syncFindButton() {
    if (m_findButton != nullptr) {
      m_findButton->setVisible(!m_window.sidebarVisible());
    }
  }

  void ViewerWindow::retainNoteEditor() {
    if (!m_pendingNote || m_pendingNote->field == nullptr) {
      return;
    }
    auto& note = *m_pendingNote;
    // The draft owns its live field until the pane is built, even if the renderer deferred the rebuild.
    note.focus = note.focus || m_window.input().focusedArea() == note.field->inputArea();
    note.editor = note.field->parent()->removeChild(note.field);
    note.field = nullptr;
  }

  // The note field floats beside its pin on the page, so the caption tools never move.
  std::unique_ptr<Node> ViewerWindow::buildNoteField(std::size_t page, annot::Point at, float pageWidth) {
    const float s = m_window.uiScale();
    const float pad = Tokens::spaceP8 * s;
    const float w = std::min(240.0F * s, pageWidth);
    auto card = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .padding = pad,
                            .fill = colorSpecFromRole(ColorRole::Popover),
                            .radius = Style::scaledRadius(Tokens::radiusR12, s), .width = w});
    card->setBorder(colorSpecFromRole(ColorRole::Stroke), 0.5F * s);
    auto note = m_pendingNote->editor ? std::move(m_pendingNote->editor) : ui::input({
        .placeholder = i18n::tr("viewer.tools.note"),
        .onSubmit =
            [this, page](const std::string& text) {
              if (!text.empty() && m_pendingNote) {
                // The place of the note's icon, by its top left corner in the file.
                const annot::Point at = m_pendingNote->at;
                const RectF icon = toFile(page, {at.x, at.y, at.x + kNoteIcon, at.y + kNoteIcon});
                addAnnotation(page, preview::kAnnotNote, kNoteRgb, annot::noteBody({icon.x0, icon.y0}, text));
              }
              endNote();
            },
    });
    note->setSize(w - 2.0F * pad, note->height());
    m_pendingNote->field = static_cast<Input*>(note.get());
    card->addChild(std::move(note));
    card->addChild(ui::label({.text = i18n::tr("viewer.note.hint"), .fontSize = Tokens::typeFootnote.size * s,
                              .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
    card->setParticipatesInLayout(false);
    const float zoom = m_model.zoom();
    float x = at.x * zoom - w - pad;
    if (x < 0.0F) {
      x = at.x * zoom + 2.0F * pad;
    }
    card->setPosition(std::clamp(x, 0.0F, std::max(0.0F, pageWidth - w)), std::max(0.0F, at.y * zoom - pad));
    m_noteCard = card.get();
    return card;
  }

  void ViewerWindow::showNote() {
    const std::size_t page = m_pendingNote->page;
    fillMarks(page);
    if (page < m_markLayers.size() && m_markLayers[page] != nullptr) {
      Node* sheet = m_markLayers[page]->parent();
      sheet->addChild(buildNoteField(page, m_pendingNote->at, sheet->width()));
    }
    m_window.invalidate();
  }

  void ViewerWindow::endNote() {
    if (!m_pendingNote) {
      return;
    }
    const std::size_t page = m_pendingNote->page;
    m_pendingNote.reset();
    if (m_noteCard != nullptr) {
      std::shared_ptr<Node> removed = m_noteCard->parent()->removeChild(std::exchange(m_noteCard, nullptr));
      m_window.input().forgetDetached();
      DeferredCall::callLater([removed] {}); // its field can be the caller
    }
    fillMarks(page);
    m_window.invalidate();
  }

  void ViewerWindow::readComment(std::size_t page, const Mark& mark) {
    if (!m_helper) {
      return;
    }
    m_helper->request({.op = preview::op::AnnotText, .b = mark.id},
                      [this, page, mark, generation = m_generation](const preview::HelperReply& reply) {
                        if (generation != m_generation || reply.msg.op != preview::op::AnnotTextReply || reply.data == nullptr) {
                          return;
                        }
                        const std::span<const std::uint8_t> bytes = reply.data->bytes();
                        const std::size_t length = reply.msg.a;
                        const auto now = std::ranges::find(m_marks[page].marks, mark.id, &Mark::id);
                        if (length == 0 || length + reply.msg.b > bytes.size() || now == m_marks[page].marks.end()) {
                          return;
                        }
                        const std::string all(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(length + reply.msg.b));
                        closeComment();
                        m_comment = Comment{.id = mark.id, .page = page, .area = now->area, .text = all.substr(0, length),
                                            .author = all.substr(length)};
                        kLog.info("page {}: mark {} says {} bytes", page + 1, mark.id, length);
                        if (page < m_markLayers.size() && m_markLayers[page] != nullptr) {
                          Node* sheet = m_markLayers[page]->parent();
                          m_window.updateInPlace([&](Renderer& renderer) {
                            sheet->addChild(buildComment(renderer, sheet->width(), sheet->height()));
                          });
                        }
                      });
  }

  std::unique_ptr<Node> ViewerWindow::buildComment(Renderer& renderer, float pageWidth, float pageHeight) {
    constexpr int kMostLines = 24;
    const float s = m_window.uiScale();
    const float zoom = m_model.zoom();
    const float pad = Tokens::spaceP12 * s;
    const float w = std::min(280.0F * s, pageWidth);
    auto card = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP4 * s, .padding = pad,
                            .fill = colorSpecFromRole(ColorRole::Popover),
                            .radius = Style::scaledRadius(Tokens::radiusR12, s), .width = w});
    card->setBorder(colorSpecFromRole(ColorRole::Stroke), 0.5F * s);
    if (!m_comment->author.empty()) {
      card->addChild(ui::label({.text = m_comment->author, .fontSize = Tokens::typeFootnote.size * s,
                                .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label2),
                                .maxWidth = w - 2.0F * pad, .maxLines = 1}));
    }
    card->addChild(ui::label({.text = m_comment->text, .fontSize = Tokens::typeBody.size * s,
                              .color = colorSpecFromRole(ColorRole::Label1), .maxWidth = w - 2.0F * pad, .maxLines = kMostLines}));
    card->setParticipatesInLayout(false);
    // Beside a small mark, under a wide one.
    const RectF& area = m_comment->area;
    const float gap = Tokens::spaceP8 * s;
    const bool beside = (area.x1 - area.x0) * zoom < w;
    float x = beside ? area.x1 * zoom + gap : area.x0 * zoom;
    if (beside && x + w > pageWidth) {
      x = area.x0 * zoom - gap - w;
    }
    card->layout(renderer); // its text sets its height, and the page clips it
    // Inside the part of the page in view: a mark at the lower edge gets its comment above it.
    const float top = m_scroll != nullptr ? std::max(0.0F, m_scroll->scrollOffset() - m_model.pageBox(m_comment->page).y0) : 0.0F;
    const float bottom = m_scroll != nullptr
        ? std::min(pageHeight, m_scroll->scrollOffset() + m_scroll->height() - m_model.pageBox(m_comment->page).y0 - gap)
        : pageHeight;
    float y = beside ? std::min(area.y0 * zoom, bottom - card->height()) : area.y1 * zoom + gap;
    if (const float above = area.y0 * zoom - gap - card->height();
        !beside && y + card->height() > bottom && (above >= top || y + card->height() > pageHeight)) {
      y = above;
    }
    card->setPosition(std::clamp(x, 0.0F, std::max(0.0F, pageWidth - w)),
                      std::clamp(y, 0.0F, std::max(0.0F, pageHeight - card->height())));
    m_commentCard = card.get();
    return card;
  }

  void ViewerWindow::closeComment() {
    m_comment.reset();
    if (m_commentCard != nullptr) {
      (void)m_commentCard->parent()->removeChild(std::exchange(m_commentCard, nullptr));
      m_window.invalidate();
    }
  }

  float ViewerWindow::pageAreaWidth() const { return m_areaWidth; }

  float ViewerWindow::pagesWidth(float paneWidth) const {
    return std::max(100.0F, paneWidth - 2.0F * Tokens::componentPagePadding * m_window.uiScale());
  }

  std::unique_ptr<Node> ViewerWindow::buildPages(Renderer& renderer) {
    const float s = m_window.uiScale();
    const float pad = Tokens::componentPagePadding * s;
    auto scroll = ui::scrollView({.viewportPaddingH = 0.0F, .viewportPaddingV = pad});
    scroll->setFlexGrow(1.0F);
    const float area = pageAreaWidth();
    // A page wider than the view pans sideways in its own scroll view; vertical scrolling passes through it.
    auto hscroll = ui::scrollView({.viewportPaddingH = pad, .viewportPaddingV = 0.0F});
    hscroll->setOrientation(ScrollOrientation::Horizontal);
    hscroll->setScrollbarVisible(false);
    hscroll->setSize(area, m_model.contentHeight());
    auto columnNode = ui::column({.align = FlexAlign::Center, .gap = DocumentModel::kPageGap,
                                  .width = std::max(area - 2.0F * pad, m_model.widestRow())});
    Node* column = columnNode.get();
    followPaper();
    const float zoom = m_model.zoom();
    Node* spread = nullptr; // the row of a page that has a partner
    for (std::size_t i = 0; i < m_pages.size(); ++i) {
      const auto [first, last] = m_model.rowAt(i);
      if (i == first) {
        spread = first == last ? nullptr
                               : column->addChild(ui::row({.align = FlexAlign::Center, .gap = DocumentModel::kSpreadGap}));
      }
      const RectF box = m_model.pageBox(i);
      const float w = box.x1 - box.x0;
      const float h = box.y1 - box.y0;
      auto sheet = ui::inputArea({.cursorShape = ::CursorShape::Text, .width = w, .height = h});
      sheet->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_MIDDLE, BTN_RIGHT}));
      sheet->setOnClick([this, i, zoom](const InputArea::PointerData& d) {
        if (d.button == BTN_RIGHT) {
          pageMenu(i, {d.localX / zoom, d.localY / zoom}, d.sceneX, d.sceneY);
        }
      });
      InputArea* sheetArea = sheet.get();
      sheet->setClipChildren(true);
      auto paper = ui::box({.fill = m_paper == Paper::White ? colorSpecFromRole(ColorRole::Fill1) : paperSpec(m_paper),
                            .width = w, .height = h});
      paper->setParticipatesInLayout(false);
      sheet->addChild(std::move(paper));
      auto image = ui::image({.fit = ImageFit::Contain, .width = w, .height = h});
      if (const TextureHandle texture = pageTexture(renderer, m_pages[i]); texture.valid()) {
        image->setExternalTexture(renderer, texture);
      }
      image->setParticipatesInLayout(false);
      m_pageImages[i] = image.get();
      sheet->addChild(std::move(image));
      auto tiles = ui::box({.width = w, .height = h});
      tiles->setParticipatesInLayout(false);
      tiles->setClipChildren(true);
      m_tileLayers[i] = tiles.get();
      sheet->addChild(std::move(tiles));
      auto layer = ui::box({.width = w, .height = h});
      layer->setParticipatesInLayout(false);
      m_markLayers[i] = layer.get();
      sheet->addChild(std::move(layer));
      // Without an edge a white page is lost on the light window, and two side by side look like one.
      auto edge = ui::box({.border = colorSpecFromRole(ColorRole::Separator), .borderWidth = std::max(1.0F, 0.5F * m_window.uiScale()),
                           .width = w, .height = h});
      edge->setParticipatesInLayout(false);
      sheet->addChild(std::move(edge));
      if (m_pendingNote && m_pendingNote->page == i) {
        sheet->addChild(buildNoteField(i, m_pendingNote->at, w));
      }
      if (m_comment && m_comment->page == i) {
        sheet->addChild(buildComment(renderer, w, h));
      }
      sheet->setOnPress([this, i, zoom, sheetArea](const InputArea::PointerData& d) {
        if (d.button == BTN_LEFT) {
          onPagePress(i, d.localX / zoom, d.localY / zoom, d.pressed, d.time);
        } else if (d.button == BTN_MIDDLE && m_scroll != nullptr && m_hscroll != nullptr) {
          m_pan = d.pressed ? std::optional<Pan>(Pan{.x = d.sceneX, .y = d.sceneY, .top = m_scroll->scrollOffset(),
                                                     .left = m_hscroll->scrollOffset()})
                            : std::nullopt;
          sheetArea->setCursorShape(d.pressed ? ::CursorShape::Grabbing
                                                : ::CursorShape::Text);
        }
      });
      sheet->setOnMotion([this, i, zoom, sheetArea](const InputArea::PointerData& d) {
        if (m_pan && m_scroll != nullptr && m_hscroll != nullptr) {
          m_hscroll->setScrollOffset(m_pan->left - (d.sceneX - m_pan->x));
          m_scroll->setScrollOffset(m_pan->top - (d.sceneY - m_pan->y));
          return;
        }
        const bool onLink = m_tool == Tool::Select && !m_selecting && linkAt(i, d.localX / zoom, d.localY / zoom) != nullptr;
        const Mark* mark = m_tool == Tool::Select && !m_selecting ? markAt(i, d.localX / zoom, d.localY / zoom) : nullptr;
        const bool onNote = mark != nullptr && mark->kind == preview::kAnnotNote;
        sheetArea->setCursorShape(onLink || onNote ? ::CursorShape::Pointer : ::CursorShape::Text);
        onPageMotion(d.localX / zoom, d.localY / zoom);
      });
      (spread != nullptr ? spread : column)->addChild(std::move(sheet));
    }
    hscroll->content()->addChild(std::move(columnNode));
    for (std::size_t i = 0; i < m_markLayers.size(); ++i) {
      fillMarks(i);
    }
    // Tiles of the old zoom go; the stretched whole page shows until the new ones come.
    for (auto it = m_tiles.begin(); it != m_tiles.end();) {
      Tile& tile = it->second;
      const RectF box = m_model.pageBox(tile.page);
      if (tile.pageWidth != static_cast<std::uint32_t>(std::lround((box.x1 - box.x0) * m_window.pixelScale()))) {
        dropTile(tile);
        it = m_tiles.erase(it);
        continue;
      }
      if (const TextureHandle texture = pageTexture(renderer, tile.px); texture.valid()) {
        tile.node = placeTile(tile);
        tile.node->setExternalTexture(renderer, texture);
      }
      ++it;
    }
    hscroll->setOnScrollChanged([this](float offset) { m_hOffset = offset; });
    hscroll->requestScrollToOffset(m_hOffset);
    m_hscroll = hscroll.get();
    m_column = column;
    scroll->content()->addChild(std::move(hscroll));
    scroll->setOnScrollChanged([this](float) {
      onScroll();
      m_window.invalidate();
    });
    scroll->setOnPinch([this](const InputArea::PinchData& data) { pinch(data); });
    scroll->setAxisFilter([this](const InputArea::PointerData& data) { return wheelZoom(data); });
    m_scroll = scroll.get();
    m_restoreScroll = m_scrollOffset > 0.0F;
    if (std::exchange(m_columnSettles, false) && !m_pinchScale) {
      settleColumn();
    }
    // A render reply can build the pages again in the middle of a pinch or a spring.
    showColumn();
    return scroll;
  }

  std::unique_ptr<Node> ViewerWindow::buildSearch() {
    forgetSidebar();
    if (m_mode != Mode::Pdf) {
      return nullptr;
    }
    const float s = m_window.uiScale();
    std::vector<std::unique_ptr<Node>> arrows;
    for (const bool forward : {false, true}) {
      arrows.push_back(ui::button({.out = &m_searchArrows[forward ? 1 : 0],
                                   .glyph = std::string(forward ? "chevron-down" : "chevron-up"),
                                   .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost,
                                   .tooltip = i18n::tr(forward ? "viewer.search.next" : "viewer.search.previous"),
                                   .radius = Tokens::sizeControlS * s / 2.0F, .width = Tokens::sizeControlS * s,
                                   .height = Tokens::sizeControlS * s, .visible = !m_searchText.empty(),
                                   .onClick = [this, forward] { moveHit(forward); }}));
    }
    auto capsule = ui::searchCapsule({
        .out = &m_searchInput,
        .placeholder = i18n::tr("viewer.search.placeholder"),
        .height = Tokens::sizeControlL,
        .scale = m_window.uiScale(),
        .value = m_searchText,
        .onChange = [this](const std::string& text) { search(text); },
        .onSubmit = [this](const std::string&) { moveHit((m_loop.wayland().keyboardModifiers() & KeyMod::Shift) == 0); },
        .onKeyEvent = [this](std::uint32_t sym, std::uint32_t) {
          if (sym != XKB_KEY_Escape || m_searchText.empty()) {
            return false;
          }
          m_searchInput->setValue("");
          search("");
          return true;
        },
        .trailing = std::move(arrows),
    });
    // A rebuild hands the keyboard focus to the new field by this key.
    m_searchInput->inputArea()->setTabFocusKey("search");
    return capsule;
  }

  void ViewerWindow::setSidebarView(SidebarView view) {
    if (view != m_sidebarView) {
      m_sidebarView = view;
      refreshSidebarList();
    }
  }

  void ViewerWindow::refreshSidebarList() {
    if (m_sidebarColumn != nullptr) {
      m_window.updateInPlace([this](Renderer& renderer) { fillSidebarList(renderer); });
    }
  }

  std::unique_ptr<Node> ViewerWindow::buildSidebarList(Renderer& renderer, float width) {
    if (m_mode != Mode::Pdf) {
      return nullptr;
    }
    auto column = ui::column({.out = &m_sidebarColumn, .align = FlexAlign::Stretch,
                              .gap = Tokens::spaceP8 * m_window.uiScale(), .flexGrow = 1.0F});
    m_sidebarWidth = width;
    fillSidebarList(renderer);
    return column;
  }

  void ViewerWindow::fillSidebarList(Renderer& renderer) {
    if (m_sidebarView == SidebarView::Outline && m_outline.empty()) {
      m_sidebarView = SidebarView::Pages;
    }
    std::vector<SidebarView> views{SidebarView::Pages};
    if (!m_outline.empty()) {
      views.push_back(SidebarView::Outline);
    }
    if (!m_searchText.empty()) {
      views.push_back(SidebarView::Results);
    }
    std::vector<std::unique_ptr<Node>> removed;
    const auto selected = static_cast<std::size_t>(std::ranges::find(views, m_sidebarView) - views.begin());
    if (m_viewSwitch != nullptr && views == m_views) {
      m_viewSwitch->setSelectedIndex(selected);
    } else {
      if (m_viewSwitch != nullptr) {
        removed.push_back(m_sidebarColumn->removeChild(std::exchange(m_viewSwitch, nullptr)));
      }
      if (views.size() > 1) {
        std::vector<ui::SegmentedOption> options;
        for (const SidebarView v : views) {
          options.push_back({.label = i18n::tr(v == SidebarView::Pages ? "viewer.sidebar.pages" : v == SidebarView::Outline ? "viewer.sidebar.outline" : "viewer.sidebar.results")});
        }
        m_sidebarColumn->insertChildAt(0, ui::segmented({.out = &m_viewSwitch,
                                                         .options = std::move(options),
                                                         .selectedIndex = selected,
                                                         .compact = true,
                                                         .equalSegmentWidths = true,
                                                         .width = m_sidebarWidth,
                                                         .onChange = [this](std::size_t i) { setSidebarView(m_views.at(i)); }}));
      }
      m_views = std::move(views);
    }
    if (m_listNode == nullptr || m_listView != m_sidebarView) {
      if (m_listNode != nullptr) {
        removed.push_back(m_sidebarColumn->removeChild(std::exchange(m_listNode, nullptr)));
      }
      forgetLists();
      auto list = m_sidebarView == SidebarView::Outline ? buildOutline(m_sidebarWidth)
                  : m_sidebarView == SidebarView::Results ? buildResults(m_sidebarWidth)
                                                           : buildThumbs(renderer, m_sidebarWidth);
      list->setFlexGrow(1.0F);
      m_listNode = m_sidebarColumn->addChild(std::move(list));
      m_listView = m_sidebarView;
      m_listFilled = true;
    }
    if (!removed.empty()) {
      m_window.input().forgetDetached(); // while the removed areas still live
    }
  }

  std::unique_ptr<Node> ViewerWindow::buildResults(float width) {
    const float s = m_window.uiScale();
    auto scroll = ui::scrollView({.viewportPaddingH = 0.0F, .viewportPaddingV = 0.0F});
    scroll->content()->setGap(Tokens::spaceP4 * s);
    scroll->content()->setAlign(FlexAlign::Stretch);
    auto count = ui::label({.out = &m_resultCount, .text = countText(), .fontSize = Tokens::typeFootnote.size * s,
                            .fontWeight = FontWeight::Medium, .color = colorSpecFromRole(ColorRole::Label2),
                            .maxLines = 1});
    auto head = ui::row({.align = FlexAlign::Center});
    head->setPadding(0.0F, Tokens::spaceP8 * s);
    head->addChild(std::move(count));
    scroll->content()->addChild(std::move(head));
    // The current hit draws its own lens row; the list only slides the hover pane and keeps it off that row.
    auto list = std::make_unique<SelectionList>(s);
    list->setGap(Tokens::spaceP4 * s);
    list->setTint(clearColorSpec());
    m_resultList = list.get();
    scroll->content()->addChild(std::move(list));
    m_resultWidth = width;
    refreshResults();
    return scroll;
  }

  std::string ViewerWindow::countText() const {
    if (m_searchText.empty() || (m_model.hitCount() == 0 && !m_model.searchDone())) {
      return {};
    }
    if (m_model.hitCount() == 0) {
      return i18n::tr("viewer.search.no-results");
    }
    return i18n::tr(m_model.searchDone() ? "viewer.search.count" : "viewer.search.count-partial", "current", m_model.currentOrdinal(),
                    "total", m_model.hitCount());
  }

  // Rows follow the scan (pages in order) in place; the current hit is a raised lens row.
  void ViewerWindow::refreshResults() {
    if (m_resultCount != nullptr) {
      (void)m_resultCount->setText(countText());
    }
    if (m_resultList == nullptr || m_searchText.empty()) {
      return;
    }
    const float s = m_window.uiScale();
    std::size_t page = m_resultRows.empty() ? 0 : m_resultRows.back().page;
    std::size_t index = m_resultRows.empty() ? 0 : m_resultRows.back().index + 1;
    for (; page < m_model.pageCount() && m_resultRows.size() < kMaxResultRows; ++page, index = 0) {
      const std::size_t hits = m_model.hits(page).size();
      for (; index < hits && m_resultRows.size() < kMaxResultRows; ++index) {
        auto row = ui::column({.align = FlexAlign::Stretch, .gap = 0.0F,
                               .radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s), .width = m_resultWidth,
                               .onClick = [this, page, index] {
                                 if (page < m_model.pageCount() && index < m_model.hits(page).size()) {
                                   m_model.setCurrentHit({.page = page, .index = index});
                                   showCurrentHit();
                                   refreshMarks();
                                 }
                               }});
        row->setPadding(Tokens::spaceP8 * s, Tokens::spaceP8 * s);
        const auto snippet = m_snippets.find(page << 32 | index);
        Label* text = nullptr;
        row->addChild(ui::label({.out = &text, .text = " ", .fontSize = Style::fontSizeCaption * s,
                                 .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 2,
                                 .ellipsize = TextEllipsize::End}));
        text->setUseMarkup(true);
        if (snippet != m_snippets.end()) {
          (void)text->setText(hitMarkup(snippet->second, m_searchText, isCurrentRow(page, index)));
        }
        row->addChild(ui::label({.text = i18n::tr("viewer.sidebar.page", "number", page + 1), .fontSize = Tokens::typeFootnote.size * s,
                                 .fontWeight = FontWeight::Medium, .color = colorSpecFromRole(ColorRole::Label2),
                                 .maxLines = 1}));
        m_resultRows.push_back({.page = page, .index = index, .row = row.get(), .snippet = text});
        m_resultList->addChild(std::move(row));
      }
    }
    const auto hit = m_model.currentHit();
    const auto now = hit ? std::optional<std::pair<std::size_t, std::size_t>>({hit->page, hit->index}) : std::nullopt;
    if (now != m_shownHit) {
      Node* current = nullptr;
      for (ResultRow& r : m_resultRows) {
        const bool on = now && r.page == now->first && r.index == now->second;
        if (on) {
          current = r.row;
        }
        r.row->setFill(on ? colorSpecFromRole(ColorRole::Lens) : clearColorSpec());
        r.row->setBorder(on ? colorSpecFromRole(ColorRole::LensEdge) : clearColorSpec(), on ? 0.5F * s : 0.0F);
        const auto snippet = m_snippets.find(static_cast<std::uint64_t>(r.page) << 32 | r.index);
        if (on != isCurrentRow(r.page, r.index) && snippet != m_snippets.end() && r.snippet != nullptr) {
          (void)r.snippet->setText(hitMarkup(snippet->second, m_searchText, on));
        }
      }
      m_resultList->setSelected(current, false);
      m_shownHit = now;
    }
    requestSnippet();
  }

  bool ViewerWindow::isCurrentRow(std::size_t page, std::size_t index) const {
    return m_shownHit && m_shownHit->first == page && m_shownHit->second == index;
  }

  void ViewerWindow::requestSnippet() {
    if (m_snippetPending || !m_helper) {
      return;
    }
    for (const ResultRow& r : m_resultRows) {
      const std::uint64_t key = static_cast<std::uint64_t>(r.page) << 32 | r.index;
      if (m_snippets.contains(key) || r.index >= m_model.hits(r.page).size()) {
        continue;
      }
      const RectF hit = toFile(r.page, m_model.hits(r.page)[r.index]);
      const float mid = (hit.y0 + hit.y1) / 2.0F;
      m_snippetPending = true;
      m_helper->request(
          {.op = preview::op::Select, .a = static_cast<std::uint32_t>(r.page), .b = preview::kSelectLine},
          areaPayload({hit.x0, mid, hit.x1, mid}),
          [this, key, generation = m_generation, search = m_search.ticket()](const preview::HelperReply& reply) {
            if (generation != m_generation) {
              return;
            }
            m_snippetPending = false;
            if (!m_search.current(search)) {
              requestSnippet();
              return;
            }
            std::string text;
            if (reply.msg.op == preview::op::SelectReply && reply.data != nullptr) {
              const auto bytes = reply.data->bytes();
              const std::size_t at = static_cast<std::size_t>(reply.msg.b) * sizeof(RectF);
              if (at + reply.msg.a <= bytes.size()) {
                text = snippetAround(std::string(reinterpret_cast<const char*>(bytes.data()) + at, reply.msg.a), m_searchText);
              }
            }
            for (const ResultRow& row : m_resultRows) {
              if ((static_cast<std::uint64_t>(row.page) << 32 | row.index) == key && row.snippet != nullptr) {
                (void)row.snippet->setText(hitMarkup(text, m_searchText, isCurrentRow(row.page, row.index)));
              }
            }
            m_snippets[key] = std::move(text);
            m_window.invalidate();
            requestSnippet();
          });
      return;
    }
  }

  std::optional<std::size_t> ViewerWindow::currentEntry() const {
    const std::size_t page = currentPage();
    std::optional<std::size_t> best;
    for (std::size_t i = 0; i < m_outline.size(); ++i) {
      const auto& target = m_outline[i].page;
      if (target && *target <= page && (!best || *target >= *m_outline[*best].page)) {
        best = i;
      }
    }
    return best;
  }

  std::unique_ptr<Node> ViewerWindow::buildOutline(float width) {
    const float s = m_window.uiScale();
    auto scroll = ui::scrollView({.viewportPaddingH = 0.0F, .viewportPaddingV = 0.0F});
    const float height = Tokens::componentSidebarRow * s;
    const auto current = currentEntry();
    m_shownEntry = current;
    m_outlineRows.assign(m_outline.size(), nullptr);
    auto list = std::make_unique<SelectionList>(s);
    m_outlineList = list.get();
    for (std::size_t i = 0; i < m_outline.size(); ++i) {
      const OutlineEntry& entry = m_outline[i];
      std::function<void()> open;
      if (entry.page) {
        open = [this, i] {
          if (i < m_outline.size() && m_outline[i].page) {
            goToPage(*m_outline[i].page);
          }
        };
      }
      auto row = ui::row({.align = FlexAlign::Center,
                          .radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s),
                          .width = width,
                          .height = height,
                          .onClick = std::move(open)});
      // Deeper levels indent up to four steps; past that the title would have no room in the narrow sidebar.
      const float indent = static_cast<float>(std::min<std::uint32_t>(entry.depth, 4)) * Tokens::spaceP12 * s;
      row->setPadding(0.0F, Tokens::spaceP8 * s, 0.0F, Tokens::spaceP8 * s + indent);
      row->addChild(ui::label({.text = entry.title, .fontSize = Style::fontSizeCaption * s,
                               .color = colorSpecFromRole(entry.page ? ColorRole::Label1 : ColorRole::Label2),
                               .maxLines = 1, .ellipsize = TextEllipsize::End, .flexGrow = 1.0F}));
      m_outlineRows[i] = row.get();
      list->addChild(std::move(row));
    }
    if (current && *current < m_outlineRows.size()) {
      list->setSelected(m_outlineRows[*current], false);
    }
    scroll->content()->addChild(std::move(list));
    return scroll;
  }

  void ViewerWindow::requestOutline() {
    m_helper->request({.op = preview::op::Outline}, [this, generation = m_generation](const preview::HelperReply& reply) {
      if (generation != m_generation || reply.msg.op != preview::op::OutlineReply || reply.data == nullptr) {
        return;
      }
      const auto bytes = reply.data->bytes();
      constexpr std::size_t kRow = 3 * sizeof(std::uint32_t);
      const std::size_t count = reply.msg.b;
      std::size_t text = count * kRow;
      if (text > bytes.size()) {
        return;
      }
      std::vector<OutlineEntry> outline;
      outline.reserve(count);
      for (std::size_t r = 0; r < count; ++r) {
        std::uint32_t v[3];
        std::memcpy(v, bytes.data() + r * kRow, sizeof(v));
        if (v[2] > bytes.size() - text) {
          return;
        }
        OutlineEntry entry{.depth = v[0], .title = std::string(reinterpret_cast<const char*>(bytes.data()) + text, v[2])};
        if (v[1] < m_model.pageCount()) {
          entry.page = v[1];
        }
        text += v[2];
        outline.push_back(std::move(entry));
      }
      m_outline = std::move(outline);
      refreshSidebarList();
    });
  }

  std::unique_ptr<Node> ViewerWindow::buildThumbs(Renderer& renderer, float width) {
    const float s = m_window.uiScale();
    auto scroll = ui::scrollView({.viewportPaddingH = 0.0F, .viewportPaddingV = Style::spaceMd * s});
    scroll->setSize(width, 0.0F);
    scroll->content()->setGap(Style::spaceMd * s);
    scroll->content()->setAlign(FlexAlign::Center);
    const std::size_t current = currentPage();
    const auto [first, last] = m_model.rowAt(current);
    m_shownPage = current;
    for (std::size_t i = 0; i < m_thumbs.size(); ++i) {
      const RectF box = m_model.pageBox(i);
      const bool shown = i >= first && i <= last;
      const float w = kThumbWidth * s;
      const float h = w * (box.y1 - box.y0) / std::max(1.0F, box.x1 - box.x0);
      auto thumb = ui::inputArea({.width = w, .height = h, .onClick = [this, i](const InputArea::PointerData&) {
        if (m_scroll != nullptr) {
          m_scroll->glideTo(m_model.pageBox(i).y0);
          onScroll();
        }
      }});
      auto paper = ui::box({.fill = colorSpecFromRole(ColorRole::Fill1), .width = w, .height = h});
      paper->setParticipatesInLayout(false);
      thumb->addChild(std::move(paper));
      auto image = ui::image({.fit = ImageFit::Contain, .width = w, .height = h});
      if (const TextureHandle texture = pageTexture(renderer, m_thumbs[i]); texture.valid()) {
        image->setExternalTexture(renderer, texture);
      }
      image->setParticipatesInLayout(false);
      m_thumbImages[i] = image.get();
      thumb->addChild(std::move(image));
      // Over the picture, which reaches to the edge and would hide it.
      auto frame = ui::box({.border = colorSpecFromRole(shown ? ColorRole::Accent : ColorRole::Separator),
                            .borderWidth = shown ? 2.0F * s : 1.0F, .width = w, .height = h});
      frame->setParticipatesInLayout(false);
      m_thumbFrames[i] = frame.get();
      thumb->addChild(std::move(frame));
      scroll->content()->addChild(std::move(thumb));
    }
    scroll->setOnScrollChanged([this](float) { requestThumbs(); });
    if (current < m_thumbFrames.size()) {
      scroll->requestScrollIntoView(m_thumbFrames[current]);
    }
    m_thumbScroll = scroll.get();
    return scroll;
  }

  void ViewerWindow::setTool(Tool tool) {
    m_tool = tool;
    const auto index = static_cast<std::size_t>(tool);
    if (m_toolSwitch != nullptr) {
      m_toolSwitch->setSelectedIndex(index);
    }
    if (m_toolButton != nullptr) {
      m_toolButton->setGlyph(kTools[index].first);
      m_toolButton->setTooltip(i18n::tr(kTools[index].second));
    }
    if (m_highlighters != nullptr) {
      m_highlighters->setVisible(tool == Tool::Highlight); // the next layout checks the room
    }
    clearSelection();
    endNote();
    closeComment();
    m_window.invalidate();
  }

  void ViewerWindow::onPagePress(std::size_t page, float x, float y, bool pressed, std::uint32_t time) {
    if (pressed) {
      m_closedComment = m_comment ? m_comment->id : 0;
      closeComment();
    }
    if (m_stamp && stampPress(page, x, y, pressed)) {
      return;
    }
    switch (m_tool) {
    case Tool::Select:
    case Tool::Highlight:
      if (pressed) {
        pressSelect(page, x, y, time);
      } else if (m_selecting) {
        m_selecting = false;
        // A click with no drag on a link follows it.
        const bool clicked = m_selection && m_lastClick.count == 1 && std::abs(x - m_selection->x0) <= 2.0F &&
                             std::abs(y - m_selection->y0) <= 2.0F;
        const Link* link = m_tool == Tool::Select && clicked ? linkAt(page, m_selection->x0, m_selection->y0) : nullptr;
        if (link != nullptr) {
          m_selection.reset();
          fillMarks(page);
          follow(*link);
          return;
        }
        // A click on a note reads it, a second one puts it away.
        if (const Mark* mark = m_tool == Tool::Select && clicked ? markAt(page, x, y) : nullptr;
            mark != nullptr && std::exchange(m_closedComment, 0) != mark->id) {
          readComment(page, *mark);
        }
        // A click with the highlighter on a highlight offers its colours and its removal.
        if (const Mark* mark = m_tool == Tool::Highlight && clicked ? markAt(page, x, y) : nullptr;
            mark != nullptr && mark->kind == preview::kAnnotHighlight && page < m_markLayers.size() && m_markLayers[page] != nullptr) {
          m_selection.reset();
          fillMarks(page);
          std::vector<ContextMenuControlEntry> entries;
          addMarkEntries(entries, *mark);
          float menuX = 0.0F;
          float menuY = 0.0F;
          Node::mapToScene(m_markLayers[page], x * m_model.zoom(), y * m_model.zoom(), menuX, menuY);
          m_window.openContextMenu(std::move(entries), menuX, menuY,
                                   [this, alive = std::weak_ptr<bool>(m_alive), page, mark = *mark,
                                    generation = m_generation](std::int32_t id) {
                                     if (!alive.expired() && generation == m_generation) {
                                       pickMarkEntry(id, page, mark);
                                     }
                                   });
          return;
        }
        m_highlightOnSelect = m_tool == Tool::Highlight;
        updateSelect(x, y);
      }
      break;
    case Tool::Note:
      if (pressed) {
        endNote();
        m_pendingNote = PendingNote{.page = page, .at = {x, y}};
        showNote();
      }
      break;
    case Tool::Draw:
      if (pressed) {
        m_drawing = true;
        m_strokePage = page;
        m_stroke = {{x, y}};
      } else if (m_drawing) {
        m_drawing = false;
        if (m_stroke.size() > 1) {
          m_pendingInk.push_back({.page = m_strokePage, .stroke = m_stroke});
          annot::Stroke stroke = m_stroke;
          for (annot::Point& p : stroke) {
            p = toFile(m_strokePage, p);
          }
          addAnnotation(m_strokePage, preview::kAnnotInk, kInkRgb, annot::inkBody({std::move(stroke)}));
        }
        m_stroke.clear();
        fillMarks(m_strokePage);
        m_window.invalidate();
      }
      break;
    case Tool::Sign:
      if (pressed) {
        placeSignature(page, x, y);
      }
      break;
    }
  }

  void ViewerWindow::onPageMotion(float x, float y) {
    if (m_stamp && m_stamp->drag != StampFocus::Drag::None) {
      StampFocus& st = *m_stamp;
      const float dx = x - st.grab.x;
      const float dy = y - st.grab.y;
      if (st.drag == StampFocus::Drag::Move) {
        st.box = {st.at.x0 + dx, st.at.y0 + dy, st.at.x1 + dx, st.at.y1 + dy};
      } else {
        const float w0 = st.at.x1 - st.at.x0;
        const float w = std::max(kStampMinWidth, w0 + dx);
        st.box = {st.at.x0, st.at.y0, st.at.x0 + w, st.at.y0 + w * (st.at.y1 - st.at.y0) / w0};
      }
      fillMarks(st.page);
      m_window.invalidate();
      return;
    }
    if (m_tool == Tool::Draw && m_drawing) {
      // Points closer than half a point add nothing to the stroke.
      if (const auto& last = m_stroke.back(); std::hypot(x - last.x, y - last.y) >= 0.5F && m_stroke.size() < 8192) {
        m_stroke.push_back({x, y});
        if (m_strokePage < m_markLayers.size() && m_markLayers[m_strokePage] != nullptr) {
          addInkSegment(m_markLayers[m_strokePage], m_stroke[m_stroke.size() - 2], m_stroke.back());
        }
        m_window.invalidate();
      }
    } else if (m_selecting) {
      updateSelect(x, y);
    }
  }

  bool ViewerWindow::stampPress(std::size_t page, float x, float y, bool pressed) {
    StampFocus& st = *m_stamp;
    if (!pressed) {
      if (st.drag == StampFocus::Drag::None) {
        return false;
      }
      st.drag = StampFocus::Drag::None;
      if (st.box.x0 != st.at.x0 || st.box.y0 != st.at.y0 || st.box.x1 != st.at.x1) {
        moveStamp(st.box);
      }
      return true;
    }
    const float handle = kStampHandle * m_window.uiScale() / m_model.zoom();
    const bool onHandle = std::abs(x - st.box.x1) <= handle && std::abs(y - st.box.y1) <= handle;
    const bool inside = x >= st.box.x0 && x <= st.box.x1 && y >= st.box.y0 && y <= st.box.y1;
    if (page != st.page || (!onHandle && !inside)) {
      const std::size_t was = st.page;
      m_stamp.reset();
      fillMarks(was);
      m_window.invalidate();
      return false;
    }
    st.drag = onHandle ? StampFocus::Drag::Resize : StampFocus::Drag::Move;
    st.grab = {x, y};
    return true;
  }

  void ViewerWindow::moveStamp(const RectF& box) {
    const auto it = std::ranges::find(m_edits, m_stamp->id, &Edit::id);
    if (it == m_edits.end() || m_saving || !m_helper) {
      m_stamp->box = m_stamp->at;
      fillMarks(m_stamp->page);
      return;
    }
    // The file on disk no longer matches once an edit it holds changes.
    if (m_savedDepth > static_cast<std::size_t>(it - m_edits.begin())) {
      m_savedDepth.reset();
    }
    Edit moved = *it;
    annot::setStampBox(moved.body, toFile(moved.page, box));
    m_undone.clear();
    m_helper->request({.op = preview::op::AnnotRemove, .b = moved.id},
                      [this, generation = m_generation](const preview::HelperReply& reply) {
                        if (generation == m_generation && reply.msg.op == preview::op::AnnotReply) {
                          rerenderPage(reply.msg.a);
                        }
                      });
    m_stamp->at = box;
    const std::uint32_t old = moved.id;
    sendAnnotation(std::move(moved), old);
    updateTitle();
  }

  void ViewerWindow::placeSignature(std::size_t page, float x, float y) {
    const auto sig = annot::loadSignature();
    if (!sig) {
      m_pendingSign = {page, {x, y}};
      m_padStrokes.clear();
      m_signing = true;
      rebuild(kPages);
      return;
    }
    // 120 pt wide, the image's aspect, centred on the click.
    const float w = 120.0F;
    const float h = w * static_cast<float>(sig->height) / static_cast<float>(sig->width);
    const annot::Signature image = annot::turned(*sig, -m_model.turns().of(page));
    addAnnotation(page, preview::kAnnotStamp, 0,
                  annot::stampBody(toFile(page, {x - w / 2.0F, y - h / 2.0F, x + w / 2.0F, y + h / 2.0F}), image.width,
                                   image.height, image.pixels));
  }

  void ViewerWindow::addAnnotation(std::size_t page, std::uint32_t kind, std::uint32_t rgb,
                                   std::vector<std::uint8_t> body) {
    m_undone.clear();
    sendAnnotation({.page = page, .kind = kind, .rgb = rgb, .body = std::move(body)});
  }

  void ViewerWindow::sendAnnotation(Edit edit, std::optional<std::uint32_t> replaces) {
    if (!m_helper) {
      return;
    }
    const std::size_t page = edit.page;
    const std::uint32_t kind = edit.kind;
    const int fd = annot::sealedMemfd(edit.body);
    if (fd < 0) {
      kLog.warn("cannot pass the annotation to the helper");
      m_readding = 0;
      return;
    }
    m_helper->request(
        {.op = preview::op::AnnotAdd, .a = static_cast<std::uint32_t>(page), .b = kind, .c = edit.rgb}, fd,
        [this, page, kind, edit = std::move(edit), replaces, generation = m_generation](const preview::HelperReply& reply) mutable {
          if (generation != m_generation) {
            return;
          }
          if (reply.msg.op != preview::op::AnnotReply) {
            kLog.warn("annotation {} on page {} refused", kind, page + 1);
            if (edit.id != 0 && edit.id == m_readding) {
              m_readding = 0;
              std::erase_if(m_undone, [&](const Edit& later) { return later.id == edit.id; });
            }
            if (std::erase_if(m_pendingInk, [&](const PendingInk& ink) { return ink.page == page && !ink.shownAfter; })
                > 0) {
              fillMarks(page);
              m_window.invalidate();
            }
            return;
          }
          // What a redo adds again has a new id; the steps still to redo follow it.
          if (edit.id != 0 && !replaces) {
            for (Edit& later : m_undone) {
              if (later.id == edit.id) {
                later.id = reply.msg.b;
              }
            }
            if (m_readding == edit.id) {
              m_readding = 0;
            }
          }
          edit.id = reply.msg.b;
          if (kind == preview::kAnnotStamp) {
            const RectF box = fromFile(page, annot::stampBox(edit.body));
            m_stamp = StampFocus{.id = edit.id, .page = page, .at = box, .box = box};
          }
          const auto old = replaces ? std::ranges::find(m_edits, *replaces, &Edit::id) : m_edits.end();
          if (old != m_edits.end()) {
            *old = std::move(edit);
          } else {
            m_edits.push_back(std::move(edit));
          }
          for (PendingInk& ink : m_pendingInk) {
            if (ink.page == page && !ink.shownAfter) {
              ink.shownAfter = m_renderOrdinal; // a render sent after this one shows the stroke
            }
          }
          kLog.info("annotated page {} kind {} ({} edits)", page + 1, kind, m_edits.size());
          updateTitle();
          rerenderPage(page);
        }
    );
    close(fd);
  }

  void ViewerWindow::rerenderPage(std::size_t page) {
    if (m_comment && m_comment->page == page) {
      closeComment(); // its mark may be gone
    }
    if (page < m_marks.size()) {
      m_marks[page].stale = true;
    }
    // The page's picture changed: what was read of it goes.
    if (m_reader && readsText(page)) {
      TextKey key = textKey(page);
      for (key.turn = 0; key.turn < 4; ++key.turn) {
        m_reader->drop(key);
      }
    }
    if (page < m_pages.size()) {
      m_pages[page].requestedWidth = 0;
      m_thumbs[page].requestedWidth = 0;
      // Its tiles render again with the edit.
      for (auto& [key, tile] : m_tiles) {
        if (tile.page == page) {
          tile.pageWidth = 0;
        }
      }
    }
    requestVisiblePages();
  }

  void ViewerWindow::changeMark(Edit edit) {
    if (!m_helper) {
      return;
    }
    if (m_stamp && m_stamp->id == edit.id) {
      const std::size_t page = m_stamp->page;
      m_stamp.reset();
      fillMarks(page);
    }
    sendChange(edit, true);
    m_undone.clear();
    m_edits.push_back(std::move(edit));
    updateTitle();
  }

  void ViewerWindow::sendChange(const Edit& edit, bool forward) {
    preview::HelperMsg msg{.op = preview::op::AnnotShow, .b = edit.id, .c = forward ? 0U : 1U};
    if (edit.change == Edit::Change::Color) {
      msg.op = preview::op::AnnotColor;
      msg.c = forward ? edit.rgb : edit.was;
    }
    m_helper->request(msg, [this, op = msg.op, generation = m_generation](const preview::HelperReply& reply) {
      if (generation != m_generation) {
        return;
      }
      if (reply.msg.op != preview::op::AnnotReply) {
        kLog.warn("a change to a mark was refused");
        return;
      }
      kLog.info("page {}: mark {} {}", reply.msg.a + 1, reply.msg.b, op == preview::op::AnnotColor ? "has another colour" : "shown or hidden");
      rerenderPage(reply.msg.a);
    });
  }

  void ViewerWindow::undo() {
    if (m_edits.empty() || m_saving || !m_helper) {
      return;
    }
    if (m_edits.back().change != Edit::Change::Add) {
      sendChange(m_edits.back(), false);
      m_undone.push_back(std::move(m_edits.back()));
      m_edits.pop_back();
      if (m_savedDepth > m_edits.size()) {
        m_savedDepth.reset();
      }
      updateTitle();
      return;
    }
    const std::uint32_t id = m_edits.back().id;
    if (m_stamp && m_stamp->id == id) {
      m_stamp.reset();
    }
    m_undone.push_back(std::move(m_edits.back()));
    m_edits.pop_back();
    if (m_savedDepth > m_edits.size()) {
      m_savedDepth.reset();
    }
    updateTitle();
    m_helper->request({.op = preview::op::AnnotRemove, .b = id},
                      [this, generation = m_generation](const preview::HelperReply& reply) {
                        if (generation != m_generation || reply.msg.op != preview::op::AnnotReply) {
                          return;
                        }
                        rerenderPage(reply.msg.a);
                      });
  }

  void ViewerWindow::redo() {
    if (m_undone.empty() || m_saving || !m_helper) {
      return;
    }
    if (m_readding != 0 && m_undone.back().id == m_readding) {
      return; // its mark is on the way back and has no id yet
    }
    Edit edit = std::move(m_undone.back());
    m_undone.pop_back();
    if (edit.change == Edit::Change::Add) {
      m_readding = edit.id;
      sendAnnotation(std::move(edit));
      return;
    }
    sendChange(edit, true);
    m_edits.push_back(std::move(edit));
    updateTitle();
  }

  namespace {
    // A save's temp file and fd copy: released by the save reply, or here when the reply never comes (the window
    // closed and dropped its helper with the save out).
    struct SaveTemp {
      int keep;
      std::string path; // empty once renamed or removed
      SaveTemp(int fd, std::string tmp) : keep(fd), path(std::move(tmp)) {}
      SaveTemp(const SaveTemp&) = delete;
      SaveTemp& operator=(const SaveTemp&) = delete;
      ~SaveTemp() {
        if (keep >= 0) {
          close(keep);
        }
        if (!path.empty()) {
          std::error_code ec;
          std::filesystem::remove(path, ec);
        }
      }
    };
  } // namespace

  void ViewerWindow::saveTo(const SaveTo& to, std::function<void()> then) {
    if (!unsaved() || m_saving || !m_helper) {
      return;
    }
    // A temp file next to the original, renamed over it once complete: a failed save leaves the original intact.
    // The real file behind a symlink is the one replaced; the link stays a link.
    std::error_code ec;
    const std::filesystem::path target = std::filesystem::canonical(m_path, ec);
    struct stat st{};
    if (ec || stat(target.c_str(), &st) != 0) {
      kLog.warn("cannot save {}: {}", m_path.string(), ec ? ec.message() : std::strerror(errno));
      return;
    }
    if (!to.copy) {
      if (const auto other = otherVersion(target, to.over)) {
        askChanged(*other, std::move(then));
        return;
      }
    }
    std::string tmp = (target.parent_path() / ("." + target.filename().string() + ".XXXXXX")).string();
    const int fd = mkostemp(tmp.data(), O_CLOEXEC);
    if (fd < 0) {
      kLog.warn("cannot save {}: {}", m_path.string(), std::strerror(errno));
      return;
    }
    // Same mode and owner as the original (mkostemp makes 0600); the owner change works only for our own files.
    (void)fchmod(fd, st.st_mode & 07777);
    (void)fchown(fd, st.st_uid, st.st_gid);
    // poppler closes the fd it gets; this copy is for the fsync once it reports done.
    auto temp = std::make_shared<SaveTemp>(fcntl(fd, F_DUPFD_CLOEXEC, 0), tmp);
    m_saving = true;
    m_helper->request(
        {.op = preview::op::Save, .a = 1}, fd,
        [this, temp, target, to, depth = m_edits.size(), then = std::move(then), generation = m_generation](const preview::HelperReply& reply) {
          const bool saved = reply.msg.op == preview::op::Saved;
          auto placed = std::make_shared<Placed>();
          // fsync and rename block for 100s of ms under disk load: they run on the file-op thread.
          andromeda::runFileOpAsync(
              [temp, target, to, placed, saved] {
                const bool written = saved && temp->keep >= 0 && fsync(temp->keep) == 0;
                if (temp->keep >= 0) {
                  close(std::exchange(temp->keep, -1));
                }
                if (!written) {
                  return false; // `temp` removes its file
                }
                const std::string part = std::exchange(temp->path, {});
                // The helper took a while to write: the file is compared again right before it is replaced.
                *placed = to.copy ? placeBeside(part, target) : placeOver(part, target, to.over);
                return placed->ok();
              },
              [this, alive = std::weak_ptr<bool>(m_alive), copy = to.copy, placed, depth, then, generation](bool ok) {
                if (alive.expired() || generation != m_generation) {
                  return;
                }
                m_saving = false;
                // The helper dropped the marks taken away before the save, whether or not the file was written.
                const std::size_t left = forgetRemoved(m_edits, depth);
                if (!ok) {
                  if (left != depth) {
                    m_savedDepth.reset();
                  }
                  if (placed->other) {
                    askChanged(*placed->other, then);
                    return;
                  }
                  kLog.warn("saving {} failed", m_path.string());
                  return;
                }
                if (copy) {
                  // The tab goes on with the copy: later saves go there, and the changed file is left alone.
                  m_path = placed->path;
                  m_documentKey = documentKey(m_path);
                  m_savedView.reset();
                  saveViewState();
                  rebuild(kAllParts); // the sidebar names the file too
                }
                m_identity = placed->file;
                m_savedDepth = left;
                kLog.info("saved {}", m_path.string());
                updateTitle();
                if (then && !unsaved()) {
                  then();
                }
              }
          );
        }
    );
    close(fd);
  }

  void ViewerWindow::askChanged(const FileId& other, std::function<void()> then) {
    kLog.info("not saved, {} changed on disk", m_path.string());
    m_window.presentAlert(
        {.title = i18n::tr("viewer.save.changed", "name", m_path.filename().string()),
         .titleEllipsize = TextEllipsize::Middle,
         .body = i18n::tr("viewer.save.changed-body"),
         .buttons = {{.text = i18n::tr("viewer.save.keep-both"), .variant = ButtonVariant::Primary,
                      .onClick = [this, then] {
                        m_window.dismissSheet();
                        saveTo({.copy = true}, then);
                      }},
                     {.text = i18n::tr("viewer.save.replace"), .variant = ButtonVariant::Destructive,
                      .onClick = [this, other, then] {
                        m_window.dismissSheet();
                        saveTo({.over = other}, then);
                      }},
                     {.text = i18n::tr("common.actions.cancel"), .onClick = [this] { m_window.dismissSheet(); }}}},
        [this] { m_window.dismissSheet(); });
  }

  void ViewerWindow::openCopy(std::function<void(std::shared_ptr<preview::SharedFd>)> ready) {
    if (!unsaved()) {
      const int fd = ::open(m_path.c_str(), O_RDONLY | O_CLOEXEC);
      if (fd < 0) {
        kLog.warn("cannot read {}: {}", m_path.string(), std::strerror(errno));
      }
      ready(fd < 0 ? nullptr : std::make_shared<preview::SharedFd>(fd));
      return;
    }
    // The file on disk stays as it is: the helper writes the pages into a file without a name.
    std::error_code ec;
    std::string tmp = (std::filesystem::temp_directory_path(ec) / "andromeda-viewer.XXXXXX").string();
    const int fd = ec ? -1 : mkostemp(tmp.data(), O_CLOEXEC);
    if (fd < 0) {
      kLog.warn("cannot copy {}: {}", m_path.string(), ec ? ec.message() : std::strerror(errno));
      ready(nullptr);
      return;
    }
    unlink(tmp.c_str());
    // poppler closes the fd it gets.
    auto copy = std::make_shared<preview::SharedFd>(fcntl(fd, F_DUPFD_CLOEXEC, 0));
    m_helper->request({.op = preview::op::Save}, fd,
                      [this, copy, ready = std::move(ready), generation = m_generation](const preview::HelperReply& reply) {
                        if (generation != m_generation) {
                          return;
                        }
                        const bool written = reply.msg.op == preview::op::Saved && copy->get() >= 0
                            && lseek(copy->get(), 0, SEEK_SET) == 0;
                        if (!written) {
                          kLog.warn("cannot copy {} with its annotations", m_path.string());
                        }
                        ready(written ? copy : nullptr);
                      });
    close(fd);
  }

  void ViewerWindow::print(desk::PrintDialog& dialog) {
    if (!canPrint() || !m_helper) {
      return;
    }
    if (m_encrypted) {
      tellPrintFailed("viewer.print.locked"); // the dialog cannot open it: it would need the password
      return;
    }
    openCopy([this, &dialog](std::shared_ptr<preview::SharedFd> copy) {
      if (!copy) {
        tellPrintFailed("viewer.print.unreadable");
        return;
      }
      m_window.exportHandle([this, &dialog, copy, alive = std::weak_ptr<bool>(m_alive)](const std::string& parent) {
        if (alive.expired()) {
          return;
        }
        dialog.print(parent, title(), copy->get(), [this, alive] {
          if (!alive.expired()) {
            tellPrintFailed("viewer.print.unavailable");
          }
        });
        kLog.info("print {}", m_path.string());
      });
    });
  }

  void ViewerWindow::tellPrintFailed(const char* reason) {
    m_window.presentAlert({.title = i18n::tr("viewer.print.failed", "name", title()),
                           .titleEllipsize = TextEllipsize::Middle,
                           .body = i18n::tr(reason),
                           .buttons = {{.text = i18n::tr("viewer.tabs.close"), .variant = ButtonVariant::Primary,
                                        .onClick = [this] { m_window.dismissSheet(); }}}},
                          [this] { m_window.dismissSheet(); });
  }

  void ViewerWindow::updateTitle() {
    if (std::string now = (unsaved() ? "* " : "") + title(); now != m_shownTitle) {
      m_shownTitle = std::move(now);
      if (m_titleChanged) {
        m_titleChanged();
      }
    }
  }

  void ViewerWindow::detach() {
    m_onScreen = false;
    if (m_reader) {
      m_reader->show({});
    }
    forgetNodes();
    forgetCaption();
    forgetSidebar();
    resetColumn();
  }

  void ViewerWindow::askSaveBeforeClose(std::function<void()> close) {
    m_window.presentAlert(
        {.title = i18n::tr("viewer.save.title", "name", m_path.filename().string()),
         .titleEllipsize = TextEllipsize::Middle,
         .body = i18n::tr("viewer.save.body"),
         .buttons = {{.text = i18n::tr("viewer.commands.save"), .variant = ButtonVariant::Primary,
                      .onClick = [this, close] {
                        m_window.dismissSheet();
                        saveThen(close);
                      }},
                     {.text = i18n::tr("viewer.save.discard"), .variant = ButtonVariant::Destructive,
                      .onClick = [this, close] {
                        m_window.dismissSheet();
                        close();
                      }},
                     {.text = i18n::tr("common.actions.cancel"), .onClick = [this] { m_window.dismissSheet(); }}}},
        [this] { m_window.dismissSheet(); });
  }

  std::unique_ptr<Node> ViewerWindow::buildSignaturePad(Renderer& renderer) {
    const float s = m_window.uiScale();
    constexpr float kPadWidth = 480.0F;
    constexpr float kPadHeight = 200.0F;
    auto sheet = ui::column({.align = FlexAlign::Center, .justify = FlexJustify::Center, .gap = Style::spaceMd * s,
                             .flexGrow = 1.0F});
    sheet->addChild(ui::label({.text = i18n::tr("viewer.signature.title"), .fontSize = Style::fontSizeBody * s,
                               .color = colorSpecFromRole(ColorRole::Label1)}));
    auto pad = ui::inputArea({.cursorShape = ::CursorShape::Crosshair, .width = kPadWidth * s, .height = kPadHeight * s});
    pad->setClipChildren(true);
    auto paper = ui::box({.fill = colorSpecFromRole(ColorRole::Fill1), .border = colorSpecFromRole(ColorRole::Separator),
                          .borderWidth = 1.0F, .radius = Style::scaledRadiusMd(s), .width = kPadWidth * s,
                          .height = kPadHeight * s});
    paper->setParticipatesInLayout(false);
    pad->addChild(std::move(paper));
    auto ink = ui::image({.fit = ImageFit::Stretch, .width = kPadWidth * s, .height = kPadHeight * s});
    ink->setParticipatesInLayout(false);
    ink->setForegroundTint(colorSpecFromRole(ColorRole::Label1));
    const auto paint = [this, image = ink.get(), kPadWidth, kPadHeight](Renderer& target) {
      const auto pixels = annot::drawSignature(m_padStrokes, static_cast<std::uint32_t>(kPadWidth),
                                               static_cast<std::uint32_t>(kPadHeight));
      if (!pixels.pixels.empty()) {
        // Black on transparent: BGRA and RGBA have identical bytes.
        image->setSourceRaw(target, pixels.pixels.data(), pixels.pixels.size(), static_cast<int>(pixels.width),
                            static_cast<int>(pixels.height), static_cast<int>(pixels.width * 4), PixmapFormat::RGBA);
      }
    };
    if (!m_padStrokes.empty()) {
      paint(renderer);
    }
    pad->addChild(std::move(ink));
    auto* input = pad.get();
    sheet->addChild(std::move(pad));
    auto buttons = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * s});
    buttons->addChild(ui::button({.text = i18n::tr("viewer.signature.clear"), .variant = ButtonVariant::Ghost, .onClick = [this] {
      m_padStrokes.clear();
      rebuild(kPages);
    }}));
    buttons->addChild(ui::button({.text = i18n::tr("common.actions.cancel"), .variant = ButtonVariant::Ghost, .onClick = [this] {
      m_signing = false;
      m_pendingSign.reset();
      rebuild(kPages);
    }}));
    Button* save = nullptr;
    buttons->addChild(ui::button({.out = &save, .text = i18n::tr("viewer.commands.save"), .enabled = !m_padStrokes.empty(),
                                  .variant = ButtonVariant::Primary, .onClick = [this, kPadWidth, kPadHeight] {
      m_signing = false;
      if (annot::saveSignature(m_padStrokes, static_cast<std::uint32_t>(kPadWidth), static_cast<std::uint32_t>(kPadHeight))
          && m_pendingSign) {
        placeSignature(m_pendingSign->first, m_pendingSign->second.x, m_pendingSign->second.y);
      }
      m_pendingSign.reset();
      rebuild(kPages);
    }}));
    input->setOnPress([this, s, paint, save](const InputArea::PointerData& d) {
      if (d.button != BTN_LEFT) {
        return;
      }
      m_padDrawing = d.pressed;
      if (d.pressed) {
        m_padStrokes.push_back({{d.localX / s, d.localY / s}});
        save->setEnabled(true);
        m_window.updateInPlace(paint);
      }
    });
    input->setOnCancel([this] { m_padDrawing = false; });
    input->setOnMotion([this, s, paint](const InputArea::PointerData& d) {
      if (m_padDrawing && !m_padStrokes.empty() && m_padStrokes.back().size() < 4096) {
        m_padStrokes.back().push_back({d.localX / s, d.localY / s});
        m_window.updateInPlace(paint);
      }
    });
    sheet->addChild(std::move(buttons));
    return sheet;
  }

  std::unique_ptr<Node> ViewerWindow::buildMessage(const std::string& title, const std::string& caption) {
    const float s = m_window.uiScale();
    const bool locked = m_mode == Mode::Locked;
    std::unique_ptr<Node> action;
    if (locked) {
      auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s,
                          .width = std::min(Tokens::componentEmptyMaxWidth * s, m_areaWidth)});
      row->addChild(ui::input({.out = &m_password, .placeholder = i18n::tr("viewer.locked.password"),
                               .fontSize = Style::fontSizeBody * s, .controlHeight = Tokens::sizeControlM * s,
                               .passwordMode = true, .invalid = !m_error.empty(), .minLayoutWidth = 0.0F,
                               .flexGrow = 1.0F, .onSubmit = [this](const std::string&) { unlock(); },
                               .submitOnFocusLoss = false}));
      row->addChild(ui::button({.text = i18n::tr("viewer.locked.unlock"), .fontSize = Style::fontSizeBody * s,
                                .variant = ButtonVariant::Primary, .height = Tokens::sizeControlM * s,
                                .onClick = [this] { unlock(); }}));
      auto form = ui::column({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s}, std::move(row));
      if (!m_error.empty()) {
        form->addChild(ui::label({.text = m_error, .fontSize = Style::fontSizeBody * s,
                                  .color = colorSpecFromRole(ColorRole::DangerText), .maxLines = 2,
                                  .textAlign = TextAlign::Center}));
      }
      action = std::move(form);
    } else {
      action = ui::button({.text = i18n::tr("viewer.commands.open"),
                           .variant = m_mode == Mode::Empty ? ButtonVariant::Primary : ButtonVariant::Default,
                           .onClick = [this] { m_window.commands().run("file.open"); }});
    }
    return ui::emptyState({.glyph = locked ? "lock" : "file", .title = title, .body = caption,
                           .titleEllipsize = TextEllipsize::Middle, .action = std::move(action), .scale = s});
  }

} // namespace viewer
