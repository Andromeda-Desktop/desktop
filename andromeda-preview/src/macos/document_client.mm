#import "document_client.h"
#import "document_service.h"

#include <cmath>
#include <utility>
#include <vector>

namespace preview {
  namespace {
    struct State {
      NSXPCConnection* connection = nil;
      std::optional<DocumentInfo> info;
      std::function<void()> failure;
      std::uint64_t sequence = 0;

      ~State() { [connection invalidate]; }

      void abort() {
        [connection invalidate];
        connection = nil;
        if (auto fail = std::exchange(failure, {})) {
          fail();
        }
      }
    };

    struct Request {
      std::weak_ptr<State> owner;
      std::uint64_t sequence;

      void finish(void (^apply)(State&)) const {
        const auto ticket = *this;
        dispatch_async(dispatch_get_main_queue(), ^{
          auto state = ticket.owner.lock();
          if (!state || !state->failure || ticket.sequence != state->sequence) {
            return;
          }
          if (!apply) {
            state->abort();
            return;
          }
          state->failure = {};
          apply(*state);
        });
      }
    };

    std::optional<std::vector<DocumentMatch>> parse(NSString* query, BOOL ok, id texts, id boxes) {
      if (!ok || ![texts isKindOfClass:NSArray.class] || ![boxes isKindOfClass:NSData.class]) {
        return std::nullopt;
      }
      NSArray* list = texts;
      NSData* data = boxes;
      if (list.count > DeskDocumentMaxMatches || data.length != list.count * 4 * sizeof(double)) {
        return std::nullopt;
      }
      const auto* box = static_cast<const double*>(data.bytes);
      std::vector<DocumentMatch> out;
      out.reserve(list.count);
      for (NSUInteger i = 0; i < list.count; ++i, box += 4) {
        if (![list[i] isKindOfClass:NSString.class]) {
          return std::nullopt;
        }
        NSString* found = list[i];
        const double x = box[0], y = box[1], width = box[2], height = box[3];
        if (!found.length ||
            [found compare:query options:NSCaseInsensitiveSearch | NSDiacriticInsensitiveSearch] != NSOrderedSame ||
            !(x >= 0 && y >= 0 && width > 0 && height > 0 && x + width <= DeskDocumentMaxPoints &&
              y + height <= DeskDocumentMaxPoints)) {
          return std::nullopt;
        }
        out.push_back(DocumentMatch{[found UTF8String], x, y, width, height});
      }
      return out;
    }

    class Session final : public DocumentSession {
    public:
      Session(NSData* bytes, Opened reply) {
        auto* connection = [[NSXPCConnection alloc] initWithServiceName:DESK_DOCUMENT_SERVICE];
        m_state->connection = connection;
        connection.remoteObjectInterface = DeskDocumentInterface();
        std::weak_ptr<State> owner = m_state;
        connection.interruptionHandler = ^{
          dispatch_async(dispatch_get_main_queue(), ^{
            if (auto state = owner.lock()) {
              state->abort();
            }
          });
        };
        connection.invalidationHandler = connection.interruptionHandler;
        [connection resume];
        const auto ticket = begin(reply);
        [proxy(ticket) open:bytes version:DeskDocumentVersion
                      reply:^(NSInteger version, DeskDocumentKind kind, NSInteger pages, double width, double height) {
          ticket.finish(^(State& state) {
            const bool image = kind == DeskDocumentPNG;
            const bool validImage = pages == 1 && width <= DeskDocumentMaxSide && height <= DeskDocumentMaxSide
                && std::floor(width) == width && std::floor(height) == height;
            if (version != DeskDocumentVersion || pages <= 0 || pages > DeskDocumentMaxPages ||
                !(width >= 1 && width <= DeskDocumentMaxPoints && height >= 1 && height <= DeskDocumentMaxPoints)
                || (image ? !validImage : kind != DeskDocumentPDF)) {
              state.abort();
              reply(std::nullopt);
              return;
            }
            state.info = DocumentInfo{image ? DocumentInfo::Kind::Image : DocumentInfo::Kind::Pdf,
                                      static_cast<std::size_t>(pages), width, height};
            reply(state.info);
          });
        }];
      }

      bool render(std::size_t page, unsigned widthPx, Rendered reply) override {
        if (!ready(page) || !reply || !widthPx || widthPx > DeskDocumentMaxSide) {
          return false;
        }
        const bool image = m_state->info->kind == DocumentInfo::Kind::Image;
        if (image && widthPx != m_state->info->width) {
          return false;
        }
        const auto ticket = begin(reply);
        [proxy(ticket) renderPage:static_cast<NSInteger>(page) width:widthPx
                           reply:^(NSInteger width, NSInteger height, NSData* data) {
          ticket.finish(^(State& state) {
            if (width != widthPx || height <= 0 || height > DeskDocumentMaxSide ||
                (image && state.info->height != height) ||
                data.length != static_cast<NSUInteger>(width * height * 4)) {
              reply(std::nullopt);
              return;
            }
            const auto* bytes = static_cast<const std::uint8_t*>(data.bytes);
            auto owner = std::shared_ptr<const void>((__bridge_retained const void*)data,
                [](const void* ptr) { CFRelease(ptr); });
            reply(DocumentFrame{image ? DocumentFrame::Format::StraightRgba : DocumentFrame::Format::OpaqueBgra,
                                Pixels{widthPx, static_cast<std::uint32_t>(height), 4U * widthPx, std::move(owner),
                                       {bytes, data.length}}});
          });
        }];
        return true;
      }

      bool connected() const override { return m_state->connection != nil; }

      bool matches(std::size_t page, std::string text, Found reply) override {
        if (!ready(page) || !reply || m_state->info->kind != DocumentInfo::Kind::Pdf || text.empty() ||
            text.size() > 256 || text.find('\0') != std::string::npos) {
          return false;
        }
        NSString* query = [[NSString alloc] initWithBytes:text.data() length:text.size() encoding:NSUTF8StringEncoding];
        if (!query) {
          return false;
        }
        const auto ticket = begin(reply);
        [proxy(ticket) findOnPage:static_cast<NSInteger>(page) text:query
                           reply:^(BOOL ok, NSArray<NSString*>* texts, NSData* boxes) {
          ticket.finish(^(State&) {
            reply(parse(query, ok, texts, boxes));
          });
        }];
        return true;
      }

    private:
      bool ready(std::size_t page) const {
        return [NSThread isMainThread] && m_state->connection && m_state->info && page < m_state->info->pages
            && !m_state->failure;
      }

      template <typename Reply>
      Request begin(Reply reply) {
        m_state->failure = [reply = std::move(reply)] { reply(std::nullopt); };
        const Request ticket{m_state, ++m_state->sequence};
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
          ticket.finish(nil);
        });
        return ticket;
      }

      id<DeskDocumentService> proxy(Request ticket) {
        return [m_state->connection remoteObjectProxyWithErrorHandler:^(NSError*) { ticket.finish(nil); }];
      }

      std::shared_ptr<State> m_state = std::make_shared<State>();
    };
  } // namespace

  std::unique_ptr<DocumentSession> openMacDocument(NSData* snapshot, DocumentSession::Opened reply) {
    if (![NSThread isMainThread] || !snapshot.length || snapshot.length > DeskDocumentMaxBytes || !reply) {
      return nullptr;
    }
    return std::make_unique<Session>(snapshot, std::move(reply));
  }
} // namespace preview
