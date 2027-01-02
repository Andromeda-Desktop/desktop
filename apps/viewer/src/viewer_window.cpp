#include "viewer_window.h"
#include "bar_parts.h"

#include "chapters_view.h"
#include "comparison.h"

#include "new_document.h"
#include "new_file.h"
#include "photo_button.h"
#include "save_copy.h"
#include "save_file.h"
#include "core/input/pointer_axis.h"
#include "core/sys/secure_wipe.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "app/command_table.h"
#include "app/print_dialog.h"
#include "app/state_store.h"
#include "core/text_clipboard.h"
#include "core/input/cursor_shape.h"
#include "notes_view.h"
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
#include "ui/controls/slider.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/wayland_seat.h"
#include "wayland/wayland_connection.h"
#include "tokens/empty.h"
#include "tokens/page.h"
#include "tokens/sidebar.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <ctime>
#include <fcntl.h>
#include <sys/stat.h>
#include <system_error>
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
    constexpr std::chrono::milliseconds kAhead{120}; // a long way waits this long for the pages it leads to
    constexpr std::chrono::milliseconds kSlow{80};   // a page that took longer to draw is kept small
    constexpr std::chrono::milliseconds kSharpen{160}; // the zoom rests before its pages are drawn to the pixel
    constexpr std::size_t kMaxResultRows = 200;
    constexpr float kThumbWidth = 104.0F;
    // Logical px of the header. Narrower, the title has no room beside all of the caption: Print and Share are in the menus
    // alone, then all but Save.
    constexpr std::array kCaptionSteps{480.0F, 400.0F};
    constexpr float kOfficeShare = 640.0F; // the first of them where the files stand in the title line

    constexpr std::uint32_t kMaxRenderWidth = 8192;
    // Device px: a whole page renders at most this wide; past it, kTile x kTile tiles show the part in view.
    constexpr std::uint32_t kBaseWidth = 2048;
    constexpr std::uint32_t kTile = 512;
    constexpr std::uint32_t kNoteRgb = 0xffd400;
    constexpr float kNoteIcon = 20.0F; // points: the side of the icon the helper gives a note
    constexpr float kStampHandle = 12.0F; // logical px: the resize handle's side, and its grab reach
    constexpr float kStampMinWidth = 24.0F; // points
    constexpr std::uint32_t kMaxPageHeight = 16384;
    constexpr std::uint32_t kImageBox = 8192;
    constexpr float kMaxLeftPixels = 25.0e6F; // 100 MB
    constexpr auto kLeftRest = std::chrono::seconds(30);
    constexpr std::uint32_t kTextBox = 8000; // a picture for the text reader: at most picture_text::kMaxPixels
    // proto MAX_PAYLOAD: a longer request ends the helper.
    constexpr std::size_t kMaxQuery = 256;
    std::string pdfFailure(const preview::HelperReply& reply, bool word) {
      if (reply.msg.op != preview::op::Error) {
        return i18n::tr("viewer.errors.helper");
      }
      const auto reason = [&] {
        switch (reply.msg.a) {
        case preview::kNotPdf: return i18n::tr(word ? "viewer.errors.damaged-word" : "viewer.errors.not-pdf");
        case preview::kDamaged: return i18n::tr(word ? "viewer.errors.damaged-word" : "viewer.errors.damaged");
        case preview::kEncryption: return i18n::tr(word ? "viewer.errors.encryption-word" : "viewer.errors.encryption");
        case preview::kPermission: return i18n::tr("viewer.errors.permission");
        case preview::kMissing: return i18n::tr("viewer.errors.missing");
        default: return i18n::tr(word ? "viewer.errors.damaged-word" : "viewer.errors.invalid-pdf");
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

    // The boxes and the text of an answer to Select; empty without any.
    void readSelect(const preview::HelperReply& reply, std::vector<RectF>& rects, std::string& text) {
      rects.clear();
      text.clear();
      const std::size_t count = reply.msg.b;
      const std::size_t length = reply.msg.a;
      const auto bytes = reply.data != nullptr ? reply.data->bytes() : std::span<const std::uint8_t>{};
      if (reply.msg.op == preview::op::SelectReply && !bytes.empty() && count * sizeof(RectF) + length <= bytes.size()) {
        rects = readRects(bytes.data(), count);
        text.assign(reinterpret_cast<const char*>(bytes.data()) + count * sizeof(RectF), length);
      }
    }

    bool samePoint(const std::optional<annot::Point>& a, const std::optional<annot::Point>& b) {
      return a.has_value() == b.has_value() && (!a || (a->x == b->x && a->y == b->y));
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
      AppLoop& loop, AppWindow& window, StateStore& state, RenderBudget& budget, TextShared& text, FileWatcher& files
  )
      : m_loop(loop), m_window(window), m_state(state), m_budget(budget), m_text(text), m_files(files) {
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
    m_coming.clear();
    if (m_budget.released) {
      m_budget.released(this);
    }
  }

  // A rebuilt ScrollView clamps its offset to its content, which is empty until the first layout: restore after it.
  void ViewerWindow::onLayout(bool active) {
    if (active && m_focusPassword && m_password != nullptr) {
      m_focusPassword = false;
      m_window.input().setFocus(m_password->inputArea());
      kLog.info("a password is asked for");
    }
    // Once per rebuild: a document shorter than the old offset clamps, and must not loop.
    // A placed note's field takes the keys at once.
    if (active && m_pendingNote && m_pendingNote->focus && m_pendingNote->field != nullptr) {
      m_pendingNote->focus = false;
      m_window.input().setFocus(m_pendingNote->field->inputArea());
    }
    if (active && m_typing && m_typing->focus && m_typing->input != nullptr) {
      m_typing->focus = false;
      m_window.input().setFocus(m_typing->input->inputArea());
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
      m_scrollOffset = pageTop(*m_restorePage);
      if (const float shift = std::exchange(m_restoreShift, 0.0F); shift != 0.0F) {
        m_scrollOffset = std::max(0.0F, m_scrollOffset + shift);
      }
      if (std::exchange(m_readAgain, false)) {
        kLog.info("read again, at page {}", *m_restorePage + 1);
      }
      if (const float down = std::exchange(m_restoreDown, 0.0F); down > 0.0F && *m_restorePage < m_model.pageCount()) {
        const float room = Tokens::spaceP40 * m_window.uiScale();
        m_scrollOffset = std::max(m_scrollOffset, m_model.pageBox(*m_restorePage).y0 + fromFile(*m_restorePage, {0.0F, down, 0.0F, down}).y0 * m_model.zoom() - room);
      }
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
    unfollow();
    m_window.animations().cancel(m_arrowFade);
    resetColumn(); // its springs call into this document
    if (unsaved()) {
      const bool kept = m_keptCount > 0 && losesWork() && !m_discard;
      kLog.info("unsaved edits {}: {}", kept ? "kept for the next time" : "dropped", m_path.string());
    }
    if (m_kept && m_keeps && (m_discard || !losesWork())) {
      m_kept->forget();
    }
    if (m_fresh && (m_discard || !losesWork())) {
      dropNew(m_state, m_path);
    }
    m_edit.reset(); // its textures go with the others
    m_wordEdit.reset();
    m_aloud.reset();
    m_reader.reset();
    m_decoder.cancel();
    dropHelper();
    m_budget.inFlight -= m_inFlight;
    unloadTextures();
    util::secureWipe(m_openPassword);
  }

  void ViewerWindow::unloadTextures() {
    std::vector<TextureHandle> textures = std::move(m_dropped);
    textures.push_back(m_photo.texture);
    if (m_photoLeft) {
      textures.push_back(m_photoLeft->texture);
    }
    for (const auto* pages : {&m_pages, &m_thumbs}) {
      std::ranges::transform(*pages, std::back_inserter(textures), &Page::texture);
      std::ranges::transform(*pages, std::back_inserter(textures), &Page::next);
      std::ranges::transform(*pages, std::back_inserter(textures), [](const Page& page) { return page.small.texture; });
    }
    for (const auto& [key, tile] : m_tiles) {
      textures.push_back(tile.px.texture);
      textures.push_back(tile.px.next);
    }
    std::ranges::transform(m_oldTiles, std::back_inserter(textures), [](const Tile& tile) { return tile.px.texture; });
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

  void ViewerWindow::clearDocument() {
    ++m_generation;
    m_decoder.cancel();
    m_decoding.clear();
    if (m_reader) {
      m_reader->show({}); // before the helper that renders for it goes
    }
    m_pageText.clear();
    m_showText = false;
    dropHelper();
    dropNext();
    m_restoreShift = 0.0F;
    m_readAgain = false;
    m_stamp.reset();
    m_pendingNote.reset();
    m_shapeFocus.reset();
    m_shapeRequest.cancel();
    m_commentCard = nullptr;
    if (m_notes) {
      m_notes->forgetCard();
      m_notes->forgetList();
      m_notes.reset();
    }
    endAloud();
    m_aloud.reset();
    if (m_chapters) {
      m_chapters->forgetList();
      m_chapters.reset();
    }
    m_typing.reset();
    m_fields.clear();
    m_places = {};
    m_filled = {};
    m_fieldFocus = 0;
    m_signatures.reset();
    m_sealView.reset();
    m_seals.clear();
    m_sealsAsked = m_sealsStale = false;
    m_saveCopy.reset();
    m_scans.reset();
    m_cleanNew = false;
    m_pagesView.reset();
    m_flow.reset();
    m_flowWait.stop();
    m_flowRead = false;
    m_flowing = false;
    m_restoreBlock = 0;
    m_restoreDown = 0.0F;
    m_hideView.reset();
    m_hideDrag.reset();
    m_edit.reset();
    if (!m_lost) {
      m_wordEdit.reset();
    } else if (m_wordEdit) {
      m_wordEdit->forget(); // what is typed meanwhile waits in it
    }
    m_formMaker.reset();
    if (m_tool == Tool::Form) {
      m_signTool = Tool::Type;
    }
    if (m_tool == Tool::Arrange || m_tool == Tool::Hide || m_tool == Tool::Edit || m_tool == Tool::Form) {
      m_tool = Tool::Select;
    }
    m_drawing = false;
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
    dropOldTiles();
    m_swaps.clear();
    m_drawnAt.clear();
    m_sharpen.stop();
    m_ahead.reset();
    m_aheadWait.stop();
    m_uploads.clear();
    m_uploadAgain.stop();
    m_jobs.clear();
    releaseJobs();
    m_pendingInk.clear();
    m_comment.reset();
    m_thumbChosen.clear();
    dropPhoto();
    dropPhotoLeft();
    m_photoAhead.reset();
    m_selection.reset();
    // The answers these wait for belong to the helper before.
    m_scanPending = m_snippetPending = m_selectPending = m_selectDirty = m_selecting = false;
    m_searchText.clear();
    m_model.clearSearch();
    m_keepHit.reset();
    m_searchKeepsView = false;
    m_scrollOffset = 0.0F;
    m_restorePage.reset();
    m_savedView.reset();
    m_hOffset = 0.0F;
    resetColumn();
    m_error.clear();
    m_making = false;
    m_noOffice = false;
    m_lockedOffice = false;
    m_unlocked = false;
  }

  void ViewerWindow::open(const std::filesystem::path& path, std::optional<FileId> file, const DocumentGroup& group) {
    m_asleep.reset();
    m_identity = file;
    clearDocument();
    m_word = false;
    m_wordEdit.reset();
    ++m_document;
    m_saving = false;
    m_file.reset();
    m_lost = false;
    m_losses = {};
    m_again.clear();
    m_waitingSave.reset();
    m_kept.reset();
    m_keptCount = 0;
    m_keeps = m_bringingBack = m_discard = false;
    m_depth = m_lastDepth = 0;
    m_savedDepth = 0;
    m_copiedDepth.reset();
    m_changing = 0;
    if (path != m_path) {
      util::secureWipe(m_openPassword);
    }
    m_path = path;
    m_fresh = isNew(m_state, path);
    m_keepPlace.reset();
    follow();
    updateTitle();
    std::string failure;
    const std::string type = contentTypeOf(path, failure);
    const auto kind = preview::kindForContentType(type);
    if (!failure.empty()) {
      fail(std::move(failure));
    } else if (kind == preview::FileKind::Pdf || g_ascii_strcasecmp(path.extension().c_str(), ".pdf") == 0) {
      openPdf();
    } else if (preview::isWordType(type)) {
      m_word = true;
      openPdf();
    } else if (kind == preview::FileKind::Image) {
      setPhotoSet(group);
      openImage();
    } else if (kind == preview::FileKind::Office) {
      openOffice();
    } else {
      fail(i18n::tr("viewer.errors.unsupported"));
    }
    rebuild();
  }

  void ViewerWindow::openLater(const std::filesystem::path& path, std::optional<FileId> file, const DocumentGroup& group) {
    m_identity = file;
    m_path = path;
    m_mode = Mode::Loading;
    m_asleep = group;
    updateTitle();
  }

  void ViewerWindow::wake() {
    if (m_asleep) {
      const DocumentGroup group = *m_asleep;
      open(std::filesystem::path(m_path), m_identity, group);
    }
  }

  bool ViewerWindow::holdsPdf() const {
    return isPdf() || (m_mode == Mode::Locked && !m_lockedOffice && !m_word) || (m_asleep && g_ascii_strcasecmp(m_path.extension().c_str(), ".pdf") == 0);
  }

  void ViewerWindow::fail(std::string reason) {
    m_mode = Mode::Error;
    m_error = std::move(reason);
    rebuild();
    checkFile();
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
      if (!m_lost) {
        m_identity = FileId::read(m_path); // the helper opens the file again
      }
      if (m_lockedOffice) {
        openOffice(value);
        rebuild();
      } else {
        openPdf(value);
      }
    }
    m_password->setValue("");
  }

  void ViewerWindow::openPdf(const std::string& password, bool kept) {
    m_mode = Mode::Loading;
    if (!m_lost) {
      m_file = OpenedFile::open(m_path);
    }
    // Without a file the helper says what is wrong with its name.
    m_helper = preview::HelperClient::start(m_word ? preview::HelperKind::Word : preview::HelperKind::Pdf, m_file ? m_file->path() : m_path.string());
    m_paper = Paper::White; // a new helper draws on white
    if (!m_helper) {
      m_lost ? tellNotRepaired(false) : fail(i18n::tr("viewer.errors.helper"));
      return;
    }
    watchHelper();
    m_loop.addSource(m_helper.get());
    std::vector<std::uint8_t> bytes(password.begin(), password.end());
    if (!password.empty() && !kept) {
      util::secureWipe(m_openPassword);
      m_openPassword = password;
    }
    m_helper->request({.op = preview::op::Info}, bytes,
                      [this, kept, generation = m_generation, withPassword = !password.empty()](const preview::HelperReply& reply) {
      if (generation != m_generation) {
        return;
      }
      if (reply.msg.op != preview::op::InfoReply || reply.msg.b == 0) {
        const bool locked = reply.msg.op == preview::op::Error && reply.msg.a == preview::kPasswordRequired;
        // Another version of a document whose password the user gave here.
        const bool again = locked && !withPassword && !m_lost && !m_openPassword.empty();
        DeferredCall::callLaterIfAlive(m_alive, [this, generation, again] {
          if (generation == m_generation) {
            dropHelper();
            if (again) {
              openPdf(m_openPassword, true);
            }
          }
        });
        if (again) {
          return;
        }
        if (locked) {
          if (withPassword) {
            util::secureWipe(m_openPassword);
          }
          m_mode = Mode::Locked;
          m_focusPassword = true;
          m_error = withPassword && !kept ? i18n::tr("viewer.locked.wrong") : "";
          rebuild();
        } else if (m_lost) {
          tellNotRepaired(false);
        } else {
          fail(pdfFailure(reply, m_word));
        }
        return;
      }
      m_unlocked = withPassword;
      m_error.clear();
      m_encrypted = withPassword;
      if (m_lost) {
        changeAgain();
      } else {
        layOutPages(reply.msg);
      }
    });
    if (!bytes.empty()) {
      util::secureWipe(bytes.data(), bytes.size());
    }
  }

  void ViewerWindow::layOutPages(const preview::HelperMsg& info, const std::vector<PageSize>& sizes) {
    m_model.reset(std::min<std::uint32_t>(info.b, 100000), static_cast<float>(info.c) / 100.0F, static_cast<float>(info.d) / 100.0F);
    m_pages.assign(m_model.pageCount(), {});
    m_thumbs.assign(m_model.pageCount(), {});
    m_links.assign(m_model.pageCount(), {});
    m_cameFrom.clear();
    m_marks.assign(m_model.pageCount(), {});
    m_pageText.assign(m_model.pageCount(), PageText::Unasked);
    for (std::size_t i = 0; i < sizes.size(); ++i) {
      m_model.setPageSize(i, sizes[i].width, sizes[i].height);
    }
    wearBefore();
    if (m_model.pageCount() > 1 && sizes.empty()) {
      requestSizes(0);
    } else {
      showPdf();
    }
  }

  std::vector<PageSize> ViewerWindow::sizesIn(const preview::HelperReply& reply) {
    std::vector<PageSize> sizes;
    if (reply.msg.op == preview::op::SizesReply && reply.data != nullptr) {
      const auto bytes = reply.data->bytes();
      sizes.resize(std::min<std::size_t>(reply.msg.b, bytes.size() / (2 * sizeof(float))));
      for (std::size_t i = 0; i < sizes.size(); ++i) {
        float size[2];
        std::memcpy(size, bytes.data() + i * sizeof(size), sizeof(size));
        sizes[i] = {size[0], size[1]};
      }
    }
    return sizes;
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
                          const std::vector<PageSize> sizes = sizesIn(reply);
                          for (std::size_t i = 0; i < sizes.size(); ++i) {
                            changed = m_model.setPageSize(first + i, sizes[i].width, sizes[i].height) || changed;
                          }
                          next = !sizes.empty() ? first + sizes.size() : next;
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
    if (const auto keep = std::exchange(m_keepPlace, std::nullopt); keep && !m_flowing && m_model.pageCount() > 0) {
      const bool there = keep->first < m_model.pageCount();
      m_restorePage = there ? keep->first : m_model.pageCount() - 1;
      m_restoreShift = there ? keep->second : 0.0F;
      m_readAgain = true;
    }
    // The words of the version before, or typed while this one opened.
    if (!m_searchText.empty() && m_model.query().empty()) {
      const std::size_t last = std::max<std::size_t>(m_model.pageCount(), 1) - 1;
      m_snippets.clear();
      m_search.advance();
      m_model.startSearch(m_searchText, std::min(m_keepHit ? m_keepHit->first : m_restorePage.value_or(0), last), 0.0F,
                          m_keepHit ? std::optional(m_keepHit->second) : std::nullopt);
      scanNext();
    }
    enterChapters();
    requestFields();
    requestSeals();
    enterNotes();
    m_notes->ask(true);
    kLog.info("opened pdf {} pages", m_model.pageCount());
    rebuild();
    if (m_opened) {
      m_opened();
    }
    if (m_cleanNew) {
      cleanScans();
    }
    if (m_lost) {
      repaired();
    } else {
      lookForUnsaved();
    }
    checkFile(); // what was written while it opened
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
    for (auto* ready : {&m_photoAhead, &m_photoLeft}) {
      if (*ready && (*ready)->path == m_path && (*ready)->version == FileId::read(m_path)) {
        showPhoto(*std::exchange(*ready, std::nullopt));
        return;
      }
    }
    if (m_mode != Mode::Image) {
      m_mode = Mode::Loading;
    }
    if (m_decoding != m_path) {
      decodePhoto(m_path);
    }
  }

  void ViewerWindow::decodePhoto(const std::filesystem::path& path, std::optional<FileId> again) {
    m_decoding = path;
    const std::optional<FileId> version = again ? again : FileId::read(path);
    m_decoder.request(path.string(), kImageBox, kImageBox, [this, path, version, again](preview::Pixels pixels) {
      if (m_decoding != path) {
        return;
      }
      m_decoding.clear();
      const bool shown = path == m_path;
      if (pixels.width == 0) {
        if (shown && !again) {
          dropPhoto();
          fail(i18n::tr("viewer.errors.image-open"));
        }
        return;
      }
      const auto width = static_cast<float>(pixels.width);
      const auto height = static_cast<float>(pixels.height);
      Photo photo{.path = path, .version = version, .pixels = std::move(pixels), .width = width, .height = height};
      if (shown && again) {
        m_identity = version;
        showPhoto(std::move(photo), m_photoPlace);
      } else if (shown) {
        showPhoto(std::move(photo));
      } else {
        m_photoAhead = std::move(photo);
      }
    });
  }

  void ViewerWindow::showPhoto(Photo photo, ZoomPan::Place place) {
    if (m_mode == Mode::Image && !m_photo.path.empty() && m_photo.path != photo.path) {
      dropPhotoLeft();
      if (m_photo.width * m_photo.height <= kMaxLeftPixels) {
        m_photoLeft = std::exchange(m_photo, {});
        m_photoLeftRest.start(kLeftRest, [this] {
          // No node shows it, so it goes without a frame.
          if (m_photoLeft && m_photoLeft->texture.valid() && m_loop.renderContext().glReady()) {
            m_loop.renderContext().textureManager().unload(m_photoLeft->texture);
          }
          m_photoLeft.reset();
        });
      }
    }
    if (m_photo.path == photo.path) {
      photo.texture = std::exchange(m_photo.texture, {}); // until the new one is on the graphics card
    }
    dropPhoto();
    m_uploads.clear(kPhotoKey);
    m_photo = std::move(photo);
    m_photoPlace = place;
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
        if (!m_photoLeft || m_photoLeft->path != next) {
          decodePhoto(next);
        }
      }
    }
    checkFile(); // what was written while it was decoded
  }

  void ViewerWindow::dropPhotoLeft() {
    m_photoLeftRest.stop();
    if (m_photoLeft && m_photoLeft->texture.valid()) {
      m_dropped.push_back(m_photoLeft->texture);
    }
    m_photoLeft.reset();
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
    if (m_photo.texture.valid() && m_photo.texture.generation != textures.generation()) {
      // The GL context was lost with the texture.
      m_photo.texture = {};
      if (m_photo.pixels.bytes.empty()) {
        decodePhoto(m_path);
      }
    }
    if (!m_photo.pixels.bytes.empty() && m_uploads.due(kPhotoKey, std::chrono::steady_clock::now())) {
      const preview::Pixels& px = m_photo.pixels;
      const TextureHandle next = textures.loadFromRaw(px.bytes.data(), px.bytes.size(), static_cast<int>(px.width),
                                                      static_cast<int>(px.height), static_cast<int>(px.stride), PixmapFormat::RGBA, true);
      if (next.valid()) {
        if (m_photo.texture.valid()) {
          m_dropped.push_back(m_photo.texture);
        }
        m_photo.texture = next;
        m_photo.pixels = {};
        m_uploads.clear(kPhotoKey);
      } else {
        uploadFailed(kPhotoKey);
      }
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
      follow();
      m_photoDirection = direction;
      m_folderIndex = static_cast<std::size_t>(next);
      m_error.clear();
      updateTitle();
      openImage();
      updateTextShown(); // the picture left behind is not read on
      rebuild(kAllParts); // the sidebar names the photo too
      return;
    }
    if (flows()) {
      m_flow->turnScreen(direction);
      return;
    }
    if (m_mode == Mode::Pdf && m_scroll != nullptr) {
      goTo(m_model.pageBox(m_model.stepRow(targetPage(), direction)).y0);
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
      float height() { return 2.0F * kPad + 2.0F * (groupHeight() + kPad) + turnHeight(); }

      enum class Shape : std::uint8_t {
        One,
        Two,
        Text, // it fits the window
      };

      std::unique_ptr<Node> choice(float s, const std::string& name, const ColorSpec& paper, const ColorSpec& ink, Shape shape,
                                   bool selected, std::function<void()> picked) {
        const float kSheetWidth = shape == Shape::Text ? 46.0F : 24.0F;
        constexpr float kSheetHeight = 34.0F;
        auto picture = ui::button({.selected = selected, .variant = ButtonVariant::Tonal, .tooltip = name,
                                   .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = kPictureWidth * s,
                                   .height = kPictureHeight * s, .onClick = std::move(picked)});
        const auto place = [s](Node& parent, std::unique_ptr<Node> node, float x, float y) {
          node->setParticipatesInLayout(false);
          node->setPosition(x * s, y * s);
          return parent.addChild(std::move(node));
        };
        const int count = shape == Shape::Two ? 2 : 1;
        float x = (kPictureWidth - static_cast<float>(count) * kSheetWidth - static_cast<float>(count - 1)) / 2.0F;
        for (int i = 0; i < count; ++i, x += kSheetWidth + 1.0F) {
          Node* sheet = place(*picture, ui::box({.fill = paper, .border = colorSpecFromRole(ColorRole::Separator), .borderWidth = 0.5F * s,
                                                 .radius = 2.0F * s, .width = kSheetWidth * s, .height = kSheetHeight * s}),
                              x, (kPictureHeight - kSheetHeight) / 2.0F);
          for (int line = 0; line < 5; ++line) {
            place(*sheet, ui::box({.fill = ink, .radius = 1.0F * s, .width = (kSheetWidth - 8.0F) * (line == 4 ? 0.56F : 1.0F) * s, .height = 1.5F * s,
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

  ColorSpec paperSpec(ViewerWindow::Paper paper) {
    using enum ViewerWindow::Paper;
    return fixedColorSpec(rgbHex(paper == Cream ? 0xf6eedd : paper == Dark ? 0x1b1b20 : 0xffffff));
  }

  ColorSpec inkSpec(ViewerWindow::Paper paper) {
    using enum ViewerWindow::Paper;
    return fixedColorSpec(rgbHex(paper == Cream ? 0x33291b : paper == Dark ? 0xdcdce2 : 0x000000));
  }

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
      m_flowing = it->value("flowing", false);
      m_office = m_officeWindow.value_or(it->value("office", false));
      m_restoreBlock = m_flowing ? it->value("block", std::size_t{0}) : 0;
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
    if (page < m_model.pageCount() && (page > 0 || m_restoreBlock > 0)) {
      m_restorePage = page;
    }
    if (m_flowing) {
      enterFlow();
      m_flow->start(0, 0.0F);
    }
  }

  void ViewerWindow::saveViewState() {
    if (m_mode != Mode::Pdf || (m_scroll == nullptr && !flows()) || m_restorePage || m_fresh) {
      return;
    }
    // Where a scroll under way ends: the window may close before it gets there.
    const ViewState view{.page = targetPage(), .fit = m_model.fit(), .zoom = m_model.zoom(), .spreads = m_model.spreads(),
                         .turns = m_model.turns(), .flowing = m_flowing, .office = m_office, .block = flows() ? m_flow->block() : 0};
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
    if (view.flowing) {
      entry["flowing"] = true;
      entry["block"] = view.block;
    }
    if (view.office) {
      entry["office"] = true;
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
    if (m_edit) {
      m_edit->finish();
      m_edit->changed();
    }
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
    // What the user is in the middle of ends; what stands on the pages goes round with them.
    m_selecting = false;
    m_drawing = false;
    m_stroke.clear();
    m_lastClick = {};
    closeComment();
    dropShape();
    for (std::size_t i = 0; i < m_pages.size(); ++i) {
      if (step(i) == 0) {
        continue;
      }
      for (PageLink& link : m_links[i].links) {
        turn(i, link.area);
      }
      for (Mark& mark : m_marks[i].marks) {
        turn(i, mark.area);
        annot::Point from{mark.ends.x0, mark.ends.y0};
        annot::Point to{mark.ends.x1, mark.ends.y1};
        if (mark.hasEnds()) {
          turnPoint(i, from);
          turnPoint(i, to);
          mark.ends = {from.x, from.y, to.x, to.y};
        }
      }
      // The pictures turn with the page, until it is drawn as it stands now.
      m_pages[i].requestedWidth = 0;
      m_thumbs[i].requestedWidth = 0;
    }
    dropOldTiles();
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
      for (auto& [page, part] : m_selection->more) {
        for (RectF& r : part.rects) {
          turn(page, r);
        }
        for (std::optional<annot::Point>* end : {&part.from, &part.to}) {
          if (*end) {
            turnPoint(page, **end);
          }
        }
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
    for (Field& field : m_fields) {
      if (step(field.page) != 0) {
        turn(field.page, field.box);
      }
    }
    if (m_typing) {
      turn(m_typing->page, m_typing->box);
      m_typing->baseline = m_typing->box.y0 + m_typing->look.size;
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
    if (m_edit) {
      m_edit->finish();
    }
    m_paper = paper;
    if (m_flow) {
      m_flow->changed();
    }
    m_helper->notify({.op = preview::op::Paper, .a = paper == Paper::Dark    ? preview::kPaperDark
                                                     : paper == Paper::Cream ? preview::kPaperCream
                                                                             : preview::kPaperWhite});
    // The old pictures stay until the new ones come.
    for (auto* pages : {&m_pages, &m_thumbs}) {
      for (Page& page : *pages) {
        page.requestedWidth = 0;
        dropSmall(page); // it may come back much later, on the wrong paper
      }
    }
    for (auto& [key, tile] : m_tiles) {
      tile.pageWidth = 0;
      swapPage(tile.page);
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
        anchor, PageView::width(), PageView::height(), [this](float scale) { return buildPageView(scale); },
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
    {
      using enum PageView::Shape;
      const bool text = m_flowing && m_comparison == nullptr;
      Flex* pages = group("viewer.page-view.pages");
      for (const auto shape : m_model.pageCount() > 1 ? std::vector{One, Two, Text} : std::vector{One, Text}) {
        pages->addChild(PageView::choice(
            scale, i18n::tr(shape == Two ? "viewer.page-view.two" : shape == Text ? "viewer.page-view.text" : "viewer.page-view.one"), paperSpec(m_paper),
            inkSpec(m_paper), shape, shape == Text ? text : !text && m_model.spreads() == (shape == Two), pick([this, shape] {
              setFlowing(shape == Text);
              if (shape != Text) {
                setSpreads(shape == Two);
              }
            })));
      }
      panel->addChild(ui::node({.height = PageView::kPad * scale}));
    }
    Flex* papers = group("viewer.page-view.paper");
    const Paper now = paperNamed(m_state.get<std::string>("/viewer/paper", "white"));
    for (const Paper paper : {Paper::White, Paper::Cream, Paper::Dark}) {
      papers->addChild(PageView::choice(scale, i18n::tr(std::string("viewer.page-view.") + paperName(paper)), paperSpec(paper),
                                        inkSpec(paper), PageView::Shape::One, now == paper, pick([this, paper] { setPaper(paper); })));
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

  // The first page starts with the room above it.
  float ViewerWindow::pageTop(std::size_t page) const { return page == 0 ? 0.0F : m_model.pageBox(page).y0; }

  void ViewerWindow::goToPage(std::size_t page) {
    if (flows() && page < m_model.pageCount()) {
      m_flow->show({.page = page}, true);
      return;
    }
    if (m_mode != Mode::Pdf || m_scroll == nullptr || m_model.pageCount() == 0) {
      return;
    }
    goTo(pageTop(std::min(page, m_model.pageCount() - 1)));
  }

  void ViewerWindow::goTo(float top) {
    const float to = std::clamp(top, 0.0F, m_scroll->maxScrollOffset());
    const bool far = std::abs(to - m_scroll->scrollOffset()) > m_scroll->height();
    m_ahead = far ? std::optional(to) : std::nullopt;
    m_aheadFrom = m_scroll->scrollTarget();
    if (!far) {
      m_aheadWait.stop();
      m_scroll->glideTo(to);
      onScroll();
      return;
    }
    if (!m_aheadWait.active()) { // a second jump does not wait longer than the first
      m_aheadWait.start(kAhead, [this] { arrive(); });
    }
    saveViewState(); // the window may close before it gets there
    requestVisiblePages();
  }

  void ViewerWindow::arrive() {
    m_aheadWait.stop();
    if (const auto to = std::exchange(m_ahead, std::nullopt); to && m_scroll != nullptr) {
      m_scroll->glideTo(*to);
      onScroll();
    }
  }

  std::pair<std::size_t, std::size_t> ViewerWindow::wayTo(float goal) const {
    // A glide over a long way starts a view before its end.
    const float view = m_scroll->height();
    const bool down = goal > m_scroll->scrollOffset();
    return m_model.visiblePages(goal - (down ? view : 0.0F), goal + view * (down ? 1.0F : 2.0F));
  }

  bool ViewerWindow::drawnAhead() const {
    const auto [first, last] = wayTo(*m_ahead);
    for (std::size_t i = first; i <= last && i < m_pages.size(); ++i) {
      if (!m_pages[i].texture.valid()) { // its pixels alone are nothing to show yet
        return false;
      }
    }
    return true;
  }

  std::size_t ViewerWindow::currentPage() const {
    return arranging()          ? m_pagesView->current()
        : flows()               ? m_flow->page()
        : m_scroll != nullptr ? m_model.pageAt(m_scroll->scrollOffset() + 1.0F)
                              : 0;
  }

  std::size_t ViewerWindow::targetPage() const {
    return m_scroll != nullptr ? m_model.pageAt(m_ahead.value_or(m_scroll->scrollTarget()) + 1.0F) : currentPage();
  }

  void ViewerWindow::onScroll() {
    if (m_scroll != nullptr) {
      m_scrollOffset = m_scroll->scrollOffset();
    }
    followDrag();
    saveViewState();
    requestVisiblePages();
    refreshLabels();
    lookForPlaces();
    textMoved();
    updateTextShown();
    if (m_comparison != nullptr && m_guidedTo != m_scroll->scrollTarget()) {
      m_guidedTo.reset();
      m_comparison->scrolled(m_compareSide);
    }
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
                        out.links.clear();
                        if (reply.msg.op != preview::op::LinksReply || reply.data == nullptr) {
                          return;
                        }
                        out.links = links::read(reply.data->bytes(), reply.msg.b);
                        for (PageLink& link : out.links) {
                          link.area = fromFile(page, link.area);
                        }
                        if (flows() && !out.links.empty()) {
                          m_flow->relook();
                        }
                        if (m_tool == Tool::Link) {
                          fillMarks(page);
                          m_window.invalidate();
                        }
                      });
  }

  const PageLink* ViewerWindow::linkAt(std::size_t page, float x, float y) const {
    if (page >= m_links.size()) {
      return nullptr;
    }
    // Between the lines of one as well: a press there is on the words beside it.
    for (const float slip : {0.0F, 2.0F}) {
      for (const PageLink& link : m_links[page].links) {
        if (x >= link.area.x0 - slip && x <= link.area.x1 + slip && y >= link.area.y0 - slip && y <= link.area.y1 + slip) {
          return &link;
        }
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
                          mark.ends = endsFromFile(page, mark.ends);
                        }
                        kLog.debug("page {} has {} marks", page + 1, out.marks.size());
                        refreshFilled(); // a signature may lie on a box of the form
                        requestMarks(page); // when an edit came meanwhile
                        if (flows()) {
                          m_flow->repaint();
                        }
                      });
  }

  const Mark* ViewerWindow::markAt(std::size_t page, float x, float y) const {
    return page < m_marks.size() ? viewer::markAt(m_marks[page].marks, x, y) : nullptr;
  }

  void ViewerWindow::follow(const PageLink& link) {
    if (const auto* place = std::get_if<LinkGoal::Place>(&link.goal.to)) {
      kLog.debug("link to page {}", place->page + 1);
      m_cameFrom.push_back(readingAt());
      goTo(Chapter{.page = place->page, .down = place->down});
      return;
    }
    const std::string& uri = std::get<std::string>(link.goal.to);
    if (!links::opens(uri)) {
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
    // Where a long way leads to: drawn first, so that the pages are there when the view is.
    const float goal = m_ahead.value_or(m_scroll->scrollTarget());
    const auto [wayFirst, wayLast] = wayTo(goal);
    const bool far = std::abs(goal - top) > view;
    for (std::size_t i = 0; i < m_pages.size(); ++i) {
      const bool needed = (i + kKeep >= first && i <= last + kKeep) || (i >= wayFirst && i <= wayLast);
      if (!needed && (m_pages[i].requestedWidth != 0 || m_pages[i].texture.valid())) {
        releasePage(m_pages, i);
      }
    }
    bool soft = false;
    const auto queuePage = [&](std::size_t i, Job::Need need) {
      if (i >= m_pages.size()) {
        return;
      }
      requestLinks(i);
      requestMarks(i);
      const RectF box = m_model.pageBox(i);
      // Past kBaseWidth the whole page stays at that width and tiles carry the detail in view.
      const auto width = std::min(kBaseWidth, static_cast<std::uint32_t>(std::lround((box.x1 - box.x0) * scale)));
      // A small change of the zoom can wait until it came to rest.
      const std::uint32_t has = m_pages[i].requestedWidth;
      if (has == width) {
        return;
      }
      if (!m_exact && has != 0 && std::abs(static_cast<float>(has) - static_cast<float>(width)) < 0.1F * static_cast<float>(width)) {
        soft = true;
        return;
      }
      m_jobs.push_back({.kind = Job::Kind::Page, .page = i, .width = width, .need = need});
    };
    for (std::size_t n = 0; far && n <= wayLast - wayFirst; ++n) { // in the order they pass
      queuePage(goal > top ? wayFirst + n : wayLast - n, Job::Need::PageInView);
    }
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
    if (soft) {
      m_sharpen.start(kSharpen, [this] {
        m_exact = true;
        requestVisiblePages();
        m_exact = false;
      });
    }
    pump();
    for (const std::size_t page : std::vector(m_swaps.begin(), m_swaps.end())) {
      finishSwap(page); // one that left the view waits for nothing
    }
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
        if (m_thumbs[i].requestedWidth != 0 || m_thumbs[i].texture.valid()) {
          releasePage(m_thumbs, i);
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
    if (m_edit && m_inFlight == 0 && m_jobs.empty() && m_swaps.empty()) { // what was typed stays until its page shows it
      m_edit->settled();
    }
    if (m_ahead && m_scroll != nullptr && drawnAhead()) {
      arrive();
    }
  }

  std::uint64_t ViewerWindow::tileKey(std::size_t page, std::uint32_t tx, std::uint32_t ty) {
    return static_cast<std::uint64_t>(page) << 32U | static_cast<std::uint64_t>(ty) << 16U | tx;
  }

  void ViewerWindow::dropTile(Tile& tile) {
    dropPage(tile.px);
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
    const bool inView = job.need == Job::Need::TileInView;
    if (inView) {
      ++m_coming[job.page];
    }
    preview::HelperMsg msg{.op = preview::op::RenderTile, .a = renderPage(job.page), .b = job.width,
                           .c = job.x, .d = job.y, .e = job.w << 16U | job.h};
    m_helper->request(msg, [this, job, inView, turn = m_model.turns().of(job.page), shape = m_shape, generation = m_generation](const preview::HelperReply& reply) {
      if (generation != m_generation) {
        return;
      }
      m_drew = std::chrono::steady_clock::now();
      endJob();
      if (inView) {
        arrivedFor(job.page);
      }
      if (shape != m_shape) {
        return;
      }
      const auto it = m_tiles.find(job.key);
      const auto& m = reply.msg;
      const bool valid = m.op == preview::op::Page && reply.data != nullptr && m.b == job.w && m.c == job.h
          && m.b <= m.d / 4 && static_cast<std::uint64_t>(m.d) * m.c <= reply.data->bytes().size();
      if (it != m_tiles.end() && it->second.pageWidth == job.width && turn == m_model.turns().of(job.page) && valid) {
        Tile& tile = it->second;
        if (tile.px.next.valid()) {
          m_dropped.push_back(std::exchange(tile.px.next, {}));
        }
        m_uploads.clear(job.page);
        tile.px.pixels = reply.data;
        tile.px.width = m.b;
        tile.px.height = m.c;
        tile.px.stride = m.d;
        tile.drawn = job.width;
        if (!m_swaps.contains(job.page)) {
          showTile(tile);
        }
        kLog.debug("tile page {} at {},{} of width {}", job.page + 1, job.x, job.y, job.width);
      }
      finishSwap(job.page);
      pump();
    });
  }

  void ViewerWindow::showTile(Tile& tile) {
    if (tile.page >= m_tileLayers.size() || m_tileLayers[tile.page] == nullptr) {
      return; // the next build places it
    }
    if (!m_uploads.due(tile.page, std::chrono::steady_clock::now())) {
      return; // with the others of its page
    }
    bool staged = true;
    m_window.updateInPlace([&](Renderer& renderer) {
      unloadDropped(renderer);
      staged = stageTile(renderer, tile);
      wearTile(renderer, tile);
    });
    if (!staged) {
      uploadFailed(tile.page);
    }
  }

  Image* ViewerWindow::placeTile(const Tile& tile) {
    Node* layer = m_tileLayers[tile.page];
    const RectF box = m_model.pageBox(tile.page);
    const float f = (box.x1 - box.x0) / static_cast<float>(tile.drawn); // logical px per tile px
    auto image = ui::image({.fit = ImageFit::Stretch, .width = static_cast<float>(tile.px.width) * f,
                            .height = static_cast<float>(tile.px.height) * f});
    image->setParticipatesInLayout(false);
    image->setPosition(static_cast<float>(tile.x) * f, static_cast<float>(tile.y) * f);
    return static_cast<Image*>(layer->addChild(std::move(image)));
  }

  void ViewerWindow::dropPage(Page& page) {
    for (const TextureHandle& texture : {page.texture, page.next, page.small.texture}) {
      if (texture.valid()) {
        m_dropped.push_back(texture);
      }
    }
    page = {};
  }

  void ViewerWindow::showRender(std::vector<Page>& cache, std::size_t page) {
    const std::vector<Image*>& images = &cache == &m_pages ? m_pageImages : m_thumbImages;
    if (page >= images.size() || images[page] == nullptr) {
      return; // the next build uploads it
    }
    m_window.updateInPlace([&](Renderer& renderer) {
      unloadDropped(renderer);
      freshenPicture(renderer, cache[page], &cache == &m_pages ? page : thumbKey(page));
      dressPage(renderer, page);
    });
  }

  void ViewerWindow::fillMarks(std::size_t i) {
    if (flows()) {
      if (!m_selection && !m_flow->selecting()) { // a drag hands its words over at its end
        m_flow->clearSelection();
      }
      m_flow->repaint();
    }
    if (i >= m_markLayers.size() || m_markLayers[i] == nullptr) {
      return;
    }
    Node* layer = m_markLayers[i];
    if (m_ghost && m_ghost->page == i) {
      m_ghost.reset();
    }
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
    if (const Selection::Part* part = m_selection ? m_selection->partOn(i) : nullptr) {
      for (const RectF& r : part->rects) {
        mark(r, ColorRole::Accent, 0.35F);
      }
    }
    markReadPage(*layer, i);
    if (hiding() || m_tool == Tool::Link || m_linking) {
      drawHide(*layer, i);
    }
    syncChosenBar();
    addFieldMarks(*layer, i);
    drawComparison(*layer, i);
    drawPlaces(*layer, i);
    drawAloud(*layer, i);
    for (const PendingInk& ink : m_pendingInk) {
      if (ink.page == i && ink.words) {
        ink.words(*layer, zoom);
      } else if (ink.page == i) {
        for (std::size_t k = 1; k < ink.stroke.size(); ++k) {
          addInkSegment(layer, ink.stroke[k - 1], ink.stroke[k], ink.pen, ink.rgb);
        }
      }
    }
    if (m_drawing && m_strokePage == i) {
      for (std::size_t k = 1; k < m_stroke.size(); ++k) {
        addInkSegment(layer, m_stroke[k - 1], m_stroke[k], penWidth(), markColor(preview::kAnnotInk).rgb);
      }
    }
    drawFocusedShape(*layer, i);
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

  void ViewerWindow::addInkSegment(Node* layer, const annot::Point& a, const annot::Point& b, float wide, std::uint32_t rgb) {
    // Round dots half a pen width apart read as one line; the page render replaces them.
    const float zoom = m_model.zoom();
    const float pen = wide * zoom;
    const float length = std::hypot(b.x - a.x, b.y - a.y) * zoom;
    const int steps = std::max(1, static_cast<int>(std::ceil(length / (pen * 0.5F))));
    for (int k = 1; k <= steps; ++k) {
      const float t = static_cast<float>(k) / static_cast<float>(steps);
      auto dot = ui::box({.fill = fixedColorSpec(rgbHex(rgb)), .radius = pen / 2.0F, .width = pen, .height = pen});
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
    placeChosenBar();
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
    if (m_chapters) {
      const auto [at, down] = readingAt();
      m_chapters->reading(at, down);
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

  void ViewerWindow::requestRender(std::vector<Page>& cache, std::size_t page, std::uint32_t width) {
    cache[page].requestedWidth = width;
    takeJob();
    if (&cache == &m_pages) {
      ++m_coming[page];
    }
    const std::uint64_t seq = ++m_renderOrdinal;
    m_helper->request(
        {.op = preview::op::Render, .a = renderPage(page), .b = width, .c = kMaxPageHeight},
        [this, &cache, page, width, seq, turn = m_model.turns().of(page), shape = m_shape, generation = m_generation,
         asked = std::chrono::steady_clock::now()](const preview::HelperReply& reply) {
          if (generation != m_generation) {
            return;
          }
          // It begins with this one when the one before is done.
          const auto now = std::chrono::steady_clock::now();
          const bool slow = now - std::max(asked, std::exchange(m_drew, now)) > kSlow;
          endJob();
          if (&cache == &m_pages) {
            arrivedFor(page);
          }
          // Sent last, so it runs after this reply is stored.
          DeferredCall::callLaterIfAlive(m_alive, [this, generation] {
            if (generation == m_generation) {
              pump();
            }
          });
          // A newer request for this page (a zoom, an edit, a turn) replaces this reply.
          if (shape != m_shape || page >= cache.size() || cache[page].requestedWidth != width || m_model.turns().of(page) != turn) {
            return;
          }
          const auto& m = reply.msg;
          // Untrusted sizes: rows must fit the stride and the mapping.
          const bool valid = m.op == preview::op::Page && reply.data != nullptr && m.b > 0 && m.c > 0
              && m.b <= kMaxRenderWidth && m.c <= kMaxPageHeight && m.b <= m.d / 4
              && static_cast<std::uint64_t>(m.d) * m.c <= reply.data->bytes().size();
          if (!valid) {
            cache[page].requestedWidth = 0;
            finishSwap(page);
            return;
          }
          Page& slot = cache[page];
          if (slot.next.valid()) {
            m_dropped.push_back(std::exchange(slot.next, {}));
          }
          m_uploads.clear(&cache == &m_pages ? page : thumbKey(page));
          slot.pixels = reply.data;
          slot.width = m.b;
          slot.height = m.c;
          slot.stride = m.d;
          slot.nextTurn = turn;
          if (&cache == &m_pages) {
            m_drawnAt[page] = seq;
            if (slow) {
              keepSmall(page);
            } else {
              dropSmall(slot);
            }
            if (!slot.texture.valid()) {
              showRender(cache, page); // better soft than blank
            }
            swapPage(page);
            finishSwap(page);
          } else {
            showRender(cache, page);
          }
          if (page == 0 && &cache == &m_pages) {
            kLog.info("shown pdf page 1");
          }
        }
    );
  }

  void ViewerWindow::search(const std::string& query) {
    const bool wasOpen = !m_searchText.empty();
    if (arranging() && !query.empty()) {
      setWord(Word::Read); // where the results show
    }
    m_searchText = capQuery(query);
    m_keepHit.reset();
    m_searchKeepsView = m_toolsFirst;
    if (!wasOpen && !m_searchText.empty()) {
      m_beforeSearch = m_scroll != nullptr ? std::optional(m_scroll->scrollOffset()) : std::nullopt;
    }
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
      const auto page = flows() ? currentPage() : m_model.pageAt(top + 1.0F);
      const float y = flows() ? std::max(0.0F, fromFile(page, {0.0F, flowPlace().second, 0.0F, flowPlace().second}).y0) : m_model.pageCount() ? (top - m_model.pageBox(page).y0) / m_model.zoom() : 0.0F;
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
          if (m_model.selectInitialHit() && !m_searchKeepsView) {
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
    if (hit && flows()) {
      m_flow->show({.page = hit->page, .area = toFile(hit->page, m_model.hits(hit->page)[hit->index])}, false);
      m_flow->repaint();
      kLog.info("shown hit page {}", hit->page + 1);
      return;
    }
    if (!hit || m_scroll == nullptr) {
      return;
    }
    const RectF box = m_model.pageBox(hit->page);
    const RectF r = m_model.hits(hit->page)[hit->index];
    const float y = box.y0 + r.y0 * m_model.zoom();
    const float top = m_ahead.value_or(m_scroll->scrollTarget());
    if (y < top || y > top + m_scroll->height() - 40.0F) {
      goTo(y - m_scroll->height() / 3.0F);
    }
    kLog.info("shown hit page {}", hit->page + 1);
  }

  void ViewerWindow::moveHit(bool forward) {
    if (forward ? m_model.nextHit(targetPage()) : m_model.previousHit(targetPage())) {
      showCurrentHit();
      refreshMarks();
    }
  }

  void ViewerWindow::Selection::join() {
    text.clear();
    const auto add = [this](const std::string& part) {
      if (!part.empty()) {
        text += text.empty() || text.ends_with('\n') ? "" : "\n";
        text += part;
      }
    };
    const auto after = more.lower_bound(page);
    for (auto it = more.begin(); it != after; ++it) {
      add(it->second.text);
    }
    add(own);
    for (auto it = after; it != more.end(); ++it) {
      add(it->second.text);
    }
  }

  void ViewerWindow::beginSelect(std::size_t page, float x, float y) {
    const auto before = std::exchange(m_selection, Selection{.page = page, .x0 = x, .y0 = y, .x1 = x, .y1 = y});
    m_selecting = true;
    if (before) {
      for (const auto& [other, part] : before->more) {
        fillMarks(other);
      }
      if (before->page != page) {
        fillMarks(before->page);
      }
    }
  }

  void ViewerWindow::updateSelect(float x, float y) {
    if (!m_selection) {
      return;
    }
    m_selection->x1 = x;
    m_selection->y1 = y;
    requestSelect();
  }

  void ViewerWindow::dragSelect(float x, float y) {
    if (!m_selection) {
      return;
    }
    Selection& s = *m_selection;
    const DocumentModel::PagePoint at = m_model.nearestPage({.page = s.page, .x = x, .y = y});
    const int over = at.page > s.page ? 1 : at.page < s.page ? -1 : 0;
    std::vector<std::size_t> left;
    std::erase_if(s.more, [&](const auto& entry) {
      const bool goes = entry.first < std::min(s.page, at.page) || entry.first > std::max(s.page, at.page);
      if (goes) {
        left.push_back(entry.first);
      }
      return goes;
    });
    for (std::size_t page = std::min(s.page, at.page); page <= std::max(s.page, at.page); ++page) {
      if (page == s.page) {
        continue;
      }
      std::optional<annot::Point> from;
      std::optional<annot::Point> to;
      if (page == at.page) {
        (over > 0 ? to : from) = annot::Point{at.x, at.y};
      }
      Selection::Part& part = s.more[page];
      if (!samePoint(part.from, from) || !samePoint(part.to, to)) {
        part.known = false;
      }
      part.from = from;
      part.to = to;
    }
    if (!left.empty()) {
      s.join();
      for (const std::size_t page : left) {
        fillMarks(page);
      }
      m_window.invalidate();
    }
    s.x1 = x;
    s.y1 = y;
    // Once the drag is on another page its own one stays as it is.
    if (std::exchange(s.over, over) != over || over == 0) {
      requestSelect();
    } else if (!m_selectPending) {
      selectNext();
    }
  }

  std::vector<std::uint8_t> ViewerWindow::dragPayload(std::size_t page, const std::optional<annot::Point>& from,
                                                      const std::optional<annot::Point>& to) const {
    // Over or under all lines is the start and the end of the text for the helper.
    constexpr float kFar = 1e5F;
    const annot::Point a = from ? toFile(page, *from) : annot::Point{0.0F, -kFar};
    const annot::Point b = to ? toFile(page, *to) : annot::Point{fileSize(page).width, kFar};
    // Not as a box: where the drag began and where it is are not its left and right corner.
    const float v[4] = {a.x, a.y, b.x, b.y};
    std::vector<std::uint8_t> out(sizeof(v));
    std::memcpy(out.data(), v, sizeof(v));
    return out;
  }

  void ViewerWindow::selectNext() {
    if (m_selectDirty) {
      requestSelect();
    } else if (requestPart()) {
      return;
    } else if (m_hideDrag) {
      hideSettle();
    } else if (m_markOnSelect && !m_selecting && m_selection) {
      m_markOnSelect = false;
      markSelection(markKind(m_tool));
    }
  }

  bool ViewerWindow::requestPart() {
    if (!m_selection) {
      return false;
    }
    for (auto& entry : m_selection->more) {
      const std::size_t page = entry.first;
      Selection::Part& part = entry.second;
      if (part.known) {
        continue;
      }
      if (readsText(page)) {
        part.known = true;
        selectReadPart(page, part);
        continue;
      }
      if (!m_helper) {
        return false;
      }
      m_selectPending = true;
      m_helper->request({.op = preview::op::Select, .a = static_cast<std::uint32_t>(page), .b = m_selection->unit},
                        dragPayload(page, part.from, part.to),
                        [this, page, from = part.from, to = part.to, generation = m_generation](const preview::HelperReply& reply) {
                          if (generation != m_generation) {
                            return;
                          }
                          m_selectPending = false;
                          if (Selection::Part* got = m_selection ? m_selection->partOn(page) : nullptr) {
                            readSelect(reply, got->rects, got->text);
                            for (RectF& r : got->rects) {
                              r = fromFile(page, r);
                            }
                            got->known = samePoint(got->from, from) && samePoint(got->to, to);
                            m_selection->join();
                            fillMarks(page);
                            m_window.invalidate();
                          }
                          selectNext();
                        });
      return true;
    }
    return false;
  }

  bool ViewerWindow::dragSelects() const {
    return m_selecting || m_hideDrag || (m_wordEdit && m_wordEdit->selecting()) || (m_tool == Tool::Edit && m_edit && m_edit->selecting());
  }

  void ViewerWindow::dragMoved(float sceneX, float sceneY) {
    if (!m_drag || m_scroll == nullptr) {
      return;
    }
    m_drag->sceneX = sceneX;
    m_drag->sceneY = sceneY;
    if (dragSelects() && m_window.input().pointerCaptured()) {
      m_scroll->dragSelect(m_dragEdge, sceneX, sceneY, m_drag->pressY, barSpace());
    } else {
      m_dragEdge.reset();
    }
  }

  // The view moved under a pointer that may be still.
  void ViewerWindow::followDrag() {
    if (!m_drag || !dragSelects() || m_drag->page >= m_markLayers.size() || m_markLayers[m_drag->page] == nullptr) {
      return;
    }
    float x = 0.0F;
    float y = 0.0F;
    (void)Node::mapFromScene(m_markLayers[m_drag->page], m_drag->sceneX, m_drag->sceneY, x, y);
    x /= m_model.zoom();
    y /= m_model.zoom();
    if (m_wordEdit) {
      m_wordEdit->motion(m_drag->page, {x, y});
    } else if (m_tool == Tool::Edit && m_edit) {
      m_edit->motion(m_drag->page, {x, y});
    } else {
      onPageMotion(x, y, false);
    }
  }

  void ViewerWindow::endDrag() {
    m_drag.reset();
    m_dragEdge.reset();
    if (m_held) {
      checkFile();
    }
  }

  void ViewerWindow::requestSelect() {
    if (m_selection && readsText(m_selection->page)) {
      m_selectDirty = false;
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
    const annot::Point press{s.x0, s.y0};
    const auto from = s.whole || s.over < 0 ? std::nullopt : std::optional(press);
    const auto to = s.whole || s.over > 0 ? std::nullopt : std::optional(s.over < 0 ? press : annot::Point{s.x1, s.y1});
    m_helper->request(
        {.op = preview::op::Select, .a = static_cast<std::uint32_t>(s.page), .b = s.unit},
        dragPayload(s.page, from, to),
        [this, page = s.page, generation = m_generation](const preview::HelperReply& reply) {
          if (generation != m_generation) {
            return;
          }
          m_selectPending = false;
          if (m_selection && !readsText(m_selection->page) && reply.msg.op == preview::op::SelectReply) {
            readSelect(reply, m_selection->rects, m_selection->own);
            for (RectF& r : m_selection->rects) {
              r = fromFile(page, r);
            }
            m_selection->join();
            fillMarks(m_selection->page);
            m_window.invalidate();
          }
          if (m_hideDrag && m_hideDrag->kind == HideDrag::Kind::Unknown) {
            hideSettle();
          }
          selectNext();
        }
    );
  }

  void ViewerWindow::pageMenu(std::size_t page, const annot::Point& at, float x, float y) {
    if (m_wordEdit) {
      wordTextMenu(page, at, x, y);
      return;
    }
    std::optional<PageLink> link;
    if (const PageLink* found = linkAt(page, at.x, at.y)) {
      link = *found;
    } else if (selectionMenu(page, x, y)) {
      return;
    }
    enum : std::int32_t { kSelectAll = 1, kCopy, kLink, kBack, kHighlight, kUnderline, kStrike, kFind, kPrint, kTurnLeft, kTurnRight, kAloud, kColors = 100 };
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
    if (link) {
      addLinkEntries(entries, *link);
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
      if (!m_word) {
        entries.push_back({.id = kHighlight, .label = i18n::tr("viewer.tools.highlight"), .enabled = !m_selection->rects.empty()});
        if (!mark && !m_selection->rects.empty()) {
          entries.push_back(colorRow(kColors, preview::kAnnotHighlight, markColor(preview::kAnnotHighlight).rgb));
        }
        entries.push_back({.id = kUnderline, .label = i18n::tr("viewer.tools.underline"), .enabled = !m_selection->rects.empty()});
        entries.push_back({.id = kStrike, .label = i18n::tr("viewer.tools.strike"), .enabled = !m_selection->rects.empty()});
        if (!link) {
          add(kLink, "links.add");
        }
      }
      add(kFind, "edit.find", i18n::tr("viewer.commands.search-for", "text", label));
      if (canReadAloud()) {
        entries.push_back({.id = kAloud, .label = i18n::tr("viewer.aloud.from-here")});
      }
    } else {
      if (!m_cameFrom.empty()) {
        entries.push_back({.id = kBack, .label = i18n::tr("viewer.links.back", "page", m_cameFrom.back().first + 1),
                           .shortcut = keyChordDisplayLabel(KeyChord{XKB_KEY_Left, KeyMod::Alt})});
      }
      if (canReadAloud()) {
        entries.push_back({.id = kAloud, .label = i18n::tr("viewer.aloud.from-here")});
      }
      add(kSelectAll, "edit.select-all");
      if (desk::PrintDialog::supported()) {
        add(kPrint, "file.print");
      }
      entries.push_back({.separator = true});
      add(kTurnLeft, "view.turn-left");
      add(kTurnRight, "view.turn-right");
    }
    m_window.openContextMenu(std::move(entries), x, y, [this, alive = std::weak_ptr<bool>(m_alive), query, page, mark, link, at,
                                                generation = m_generation](std::int32_t id) {
      if (alive.expired() || generation != m_generation || (mark && pickMarkEntry(id, page, *mark))
          || (link && pickLinkEntry(id, page, *link))) {
        return;
      }
      if (const HighlightColor* color = pickedColor(id, kColors, preview::kAnnotHighlight)) {
        setMarkColor(preview::kAnnotHighlight, *color);
        markSelection(preview::kAnnotHighlight);
        return;
      }
      switch (id) {
      case kSelectAll: m_window.commands().run("edit.select-all"); break;
      case kCopy: m_window.commands().run("edit.copy"); break;
      case kLink: addLink(); break;
      case kBack: back(); break;
      case kAloud: readAloudFrom(page, at); break;
      case kPrint: m_window.commands().run("file.print"); break;
      case kHighlight: markSelection(preview::kAnnotHighlight); break;
      case kUnderline: markSelection(preview::kAnnotUnderline); break;
      case kStrike: markSelection(preview::kAnnotStrike); break;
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
    if (m_wordEdit) {
      m_wordEdit->selectAll();
      return;
    }
    if (arranging()) {
      m_pagesView->chooseAll();
      return;
    }
    if (flows()) {
      m_flow->selectPage();
      return;
    }
    if (m_tool == Tool::Form && m_formMaker) {
      m_formMaker->takeAll(currentPage());
      return;
    }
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
    m_selection = Selection{.page = page, .x1 = (box.x1 - box.x0) / zoom, .y1 = (box.y1 - box.y0) / zoom, .whole = true};
    requestSelect();
  }

  void ViewerWindow::copySelection() {
    if (m_wordEdit) {
      m_wordEdit->copy();
      return;
    }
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

  void ViewerWindow::showSaveCopy(desk::FileChooser* chooser, LinkShare* link, bool inside) {
    if (m_mode != Mode::Pdf) {
      return;
    }
    finishTyping();
    if (m_word) {
      saveWordCopy(chooser);
      return;
    }
    std::vector<float> widths(m_model.pageCount());
    for (std::size_t i = 0; i < widths.size(); ++i) {
      const RectF box = m_model.pageBox(i);
      widths[i] = (m_model.turns().of(i) % 2 == 0 ? box.x1 - box.x0 : box.y1 - box.y0) / m_model.zoom();
    }
    SaveCopy::Host host{
        .loop = &m_loop, .window = &m_window, .chooser = chooser, .link = link, .path = m_path,
        .version = unsaved() || m_encrypted ? std::optional<FileId>() : FileId::read(m_path), .page = currentPage(), .widths = std::move(widths),
        .sealed = !m_seals.empty(),
        .document = [this](std::function<void(std::shared_ptr<preview::SharedFd>)> ready) { openCopy(std::move(ready)); },
        .anchor = [this]() -> const Node* {
          return m_saveMore != nullptr ? static_cast<const Node*>(m_saveMore) : m_saveNow != nullptr ? m_saveNow : m_root;
        },
        .shown = [this](bool open) {
          if (Button* from = m_saveMore != nullptr ? m_saveMore : m_saveNow) {
            from->setHoveredVisual(open);
          }
        },
        .toast = [this](std::string text, std::string action, std::function<void()> run) {
          if (m_toast) {
            m_toast(std::move(text), std::move(action), std::move(run));
          }
        },
        .look = [this, depth = m_depth, generation = m_generation](std::vector<OfficePlace> places) {
          if (generation == m_generation && depth == m_depth) { // the pages are still the ones they are on
            showPlaces(std::move(places));
          }
        },
        .saved = [this, depth = holdDepth(), generation = m_generation] {
          if (generation == m_generation) {
            m_copiedDepth = *depth; // what the person typed is safe in the copy
          }
        }};
    if (!m_saveCopy) {
      m_saveCopy = std::make_unique<SaveCopy>(host);
    }
    inside ? m_saveCopy->openInside(std::move(host)) : m_saveCopy->open(std::move(host));
  }

  void ViewerWindow::searchFor(const std::string& query) {
    if (m_searchInput != nullptr) {
      m_searchInput->setValue(query);
    }
    search(query);
  }

  void ViewerWindow::focusSearch() {
    if (hiding()) { // what is looked for then is what has to go
      if (m_hideInput == nullptr) {
        toggleHidePanel();
      }
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        if (m_hideInput != nullptr) {
          m_window.input().setFocus(m_hideInput->inputArea());
        }
      });
      return;
    }
    m_toolsFirst = false;
    if (!m_searchOnTop) {
      m_window.revealSidebar();
    }
    if (m_searchInput != nullptr) {
      m_window.input().setFocus(m_searchInput->inputArea());
    }
  }

  void ViewerWindow::zoomIn() {
    if (arranging()) {
      m_pagesView->resize(1);
      return;
    }
    if (flows()) {
      setFlowSize(flowSize() + 1);
      return;
    }
    if (m_mode == Mode::Image) {
      if (m_photoCanvas != nullptr) {
        m_photoCanvas->zoomBy(1.25F);
      }
    } else {
      zoomTo([this] { m_model.zoomBy(1.25F); });
    }
  }

  void ViewerWindow::zoomOut() {
    if (arranging()) {
      m_pagesView->resize(-1);
      return;
    }
    if (flows()) {
      setFlowSize(flowSize() - 1);
      return;
    }
    if (m_mode == Mode::Image) {
      if (m_photoCanvas != nullptr) {
        m_photoCanvas->zoomBy(0.8F);
      }
    } else {
      zoomTo([this] { m_model.zoomBy(0.8F); });
    }
  }

  void ViewerWindow::zoomFit() {
    if (flows()) {
      setFlowSize(0);
      return;
    }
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
    if (flows()) {
      setFlowSize(0);
      return;
    }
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
      const float top = pageTop(page);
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
      relayoutColumn([this, width] { m_model.setViewportWidth(pagesWidth(width)); }, width - besideWidth(width), -1.0F, -1.0F);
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
      if (m_scrollOffset == 0.0F && anchorY < 0.0F) { // who reads at the very top stays there
        m_columnY.shift -= m_columnY.scroll;
        m_columnY.scroll = 0.0F;
      }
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
    if (flows()) {
      m_flowWheel -= static_cast<float>(data.axisValue) / 15.0F;
      if (const int steps = static_cast<int>(m_flowWheel); steps != 0) {
        m_flowWheel -= static_cast<float>(steps);
        setFlowSize(flowSize() + steps);
      }
      return true;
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
    if (m_chapters && m_chapters->onKey(event)) {
      return true;
    }
    if (arranging() && m_pagesView->onKey(event)) {
      return true;
    }
    if (m_edit && m_edit->onKey(event)) {
      return true;
    }
    if (m_wordEdit && m_wordEdit->onKey(event)) {
      return true;
    }
    if (m_tool == Tool::Form && m_formMaker && m_formMaker->onKey(event)) {
      return true;
    }
    if (m_tool != Tool::Form && !flows() && fieldKey(event)) {
      return true;
    }
    if (aloudKey(event)) {
      return true;
    }
    if (event.sym == XKB_KEY_Left && (event.modifiers & KeyMod::Alt) != 0 && !m_cameFrom.empty()) {
      back();
      return true;
    }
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
      if (flows()) {
        m_flow->toEnd(event.sym == XKB_KEY_End);
        return true;
      }
      if (m_mode == Mode::Pdf && m_scroll != nullptr && m_model.pageCount() > 0) {
        goTo(event.sym == XKB_KEY_Home ? 0.0F : m_model.pageBox(m_model.pageCount() - 1).y0);
        return true;
      }
      return false;
    case XKB_KEY_F2: return m_chapters && m_sidebarView == SidebarView::Outline && m_chapters->rename();
    case XKB_KEY_F3:
    case XKB_KEY_Return:
      if (!m_searchText.empty()) {
        moveHit(!shift);
        return true;
      }
      return false;
    case XKB_KEY_Escape:
      if ((m_notes && m_notes->cancel()) || (m_chapters && m_chapters->cancel())) {
        return true;
      }
      if (m_comment) {
        closeComment();
        return true;
      }
      if (m_shapeFocus) {
        dropShape();
        return true;
      }
      if (m_stamp) {
        const std::size_t page = m_stamp->page;
        m_stamp.reset();
        fillMarks(page);
        m_window.invalidate();
        return true;
      }
      if (m_pendingNote) {
        endNote(false);
        return true;
      }
      if (!m_searchText.empty()) {
        if (m_searchInput != nullptr) {
          m_searchInput->setValue("");
        }
        search("");
        return true;
      }
      if (m_selection) {
        clearSelection();
        return true;
      }
      if (aloudShown() && wordOf(m_tool) == Word::Read) {
        endAloud();
        return true;
      }
      endPlaces();
      setWord(Word::Read);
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
    if (m_typing) {
      m_typing->input = nullptr;
      m_typing->card = nullptr;
      m_typing->other = nullptr;
      m_typing->focus = true;
    }
    if (m_pagesView) {
      m_pagesView->forget();
    }
    if (m_flow) {
      m_flow->forget();
    }
    if (m_edit) {
      m_edit->forget();
    }
    if (m_wordEdit) {
      m_wordEdit->forget();
    }
    m_ghost.reset();
    m_root = nullptr;
    m_bars = nullptr;
    m_chosenBar = nullptr;
    m_hideSide = nullptr;
    m_hideInput = nullptr;
    if (m_hideView) {
      m_hideView->forgetSidebar();
    }
    forgetTools();
    if (m_mode != Mode::Image && m_officeBar == nullptr) { // a photo has them in the caption, Office mode at the foot
      m_pageInput = nullptr;
      m_viewButton = nullptr;
      m_zoomLabel = m_zoomOut = m_zoomIn = nullptr;
    }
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
    for (Tile& tile : m_oldTiles) {
      tile.node = nullptr;
    }
    for (auto& [key, tile] : m_tiles) {
      tile.node = nullptr;
    }
    m_tileLayers.assign(m_pages.size(), nullptr);
    m_pageImages.assign(m_pages.size(), nullptr);
    m_markLayers.assign(m_pages.size(), nullptr);
  }

  void ViewerWindow::forgetCaption() {
    forgetCaptionEnd();
    forgetOffice();
    m_undoButton = m_redoButton = nullptr;
  }

  void ViewerWindow::forgetCaptionEnd() {
    m_makePdfButton = nullptr;
    if (m_mode == Mode::Image) {
      m_zoomLabel = m_zoomOut = m_zoomIn = nullptr;
    }
    m_sealButton = nullptr;
    m_shareButton = nullptr;
    m_saveBar = nullptr;
    m_saveNow = m_saveMore = nullptr;
    m_saveLine = nullptr;
    m_printButton = nullptr;
    m_officeButton = nullptr;
    m_findButton = nullptr;
  }

  void ViewerWindow::forgetSidebar() {
    if (!m_searchOnTop) {
      forgetSearch();
    }
    m_sidebarColumn = nullptr;
    m_viewSwitch = nullptr;
    m_listNode = nullptr;
    if (m_pagesView) {
      m_pagesView->forgetSidebar();
    }
    forgetLists();
  }

  void ViewerWindow::forgetLists() {
    if (m_notes) {
      m_notes->forgetList();
    }
    m_thumbScroll = nullptr;
    if (m_chapters) {
      m_chapters->forgetList();
    }
    m_thumbImages.assign(m_thumbs.size(), nullptr);
    m_thumbFrames.assign(m_thumbs.size(), nullptr);
    m_thumbMarks.assign(m_thumbs.size(), nullptr);
    endThumbDrag();
    m_thumbLine = nullptr;
    m_resultRows.clear();
    m_resultList = nullptr;
    m_resultCount = nullptr;
    m_shownHit.reset();
  }

  std::unique_ptr<Node> ViewerWindow::build(Renderer& renderer, float width, float height) {
    unloadDropped(renderer);
    forgetNodes();
    const float before = m_areaHeight;
    if (m_window.fullscreen()) {
      forgetCaption(); // it is gone, and none is built
    } else if (!m_window.barsShown() && m_officeBar != nullptr) {
      forgetOffice();
    }
    const float top = m_window.contentTop();
    if (std::exchange(m_keepLine, false) && m_builtTop > 0.0F) {
      m_scrollOffset = std::max(0.0F, m_scrollOffset + top - m_builtTop);
    }
    m_builtTop = top;
    m_areaWidth = width;
    m_areaHeight = height;
    // The caption can precede content, so publish the scale after the pane receives its actual size.
    if (m_mode == Mode::Pdf) {
      keepPlace(before, [&] { m_model.setViewportWidth(pagesWidth(width)); });
      refreshZoom();
    }
    auto root = ui::column({.align = FlexAlign::Stretch, .width = width, .height = height});
    switch (m_mode) {
    case Mode::Empty:
      root->addChild(buildMessage(i18n::tr("viewer.empty.title"), i18n::tr("viewer.empty.caption")));
      break;
    case Mode::Loading:
      root->addChild(m_making ? buildMaking() : ui::node({.flexGrow = 1.0F}));
      break;
    case Mode::Locked:
      m_unlockPane = root.get();
      root->addChild(buildMessage(i18n::tr("viewer.locked.title"),
                                  m_lost && unsaved() ? i18n::tr("viewer.repair.locked")
                                                      : i18n::tr("viewer.locked.caption", "name", m_path.filename().string())));
      break;
    case Mode::Error:
      root->addChild(buildMessage(m_noOffice ? i18n::tr("viewer.office.needs", "name", m_path.filename().string()) : i18n::tr("viewer.errors.file-open"), m_error));
      break;
    case Mode::Image:
      root->addChild(buildPhoto(renderer));
      break;
    case Mode::Pdf:
      if (besideWidth(width) > 0.0F) {
        auto both = ui::row({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
        both->addChild(buildPages(renderer));
        both->addChild(buildHidePanel(besideWidth(width), height));
        root->addChild(std::move(both));
        break;
      }
      root->addChild(arranging() ? m_pagesView->build(renderer, width, height, barSpace(false)) : flows() ? buildFlow() : buildPages(renderer));
      break;
    }
    m_onScreen = true;
    m_root = root.get();
    if (m_mode == Mode::Pdf) {
      addHidePanel(renderer);
      addBars(renderer);
    }
    if (m_mode == Mode::Image || m_mode == Mode::Pdf) {
      addTextButton(renderer, *root);
    }
    DeferredCall::callLaterIfAlive(m_alive, [this, generation = m_generation] {
      if (generation == m_generation) {
        requestVisiblePages();
        updateTextShown();
        // What a tab behind, or a sheet, made wait.
        if (m_held) {
          checkFile();
        } else {
          sayChanged();
        }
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
    const float scale = m_mode == Mode::Image ? m_photoPlace.scale : flows() ? FlowView::factor(flowSize()) : m_model.zoom();
    return std::format("{}%", std::lround(scale * 100.0F));
  }

  void ViewerWindow::refreshZoom() {
    if (m_zoomLabel != nullptr) {
      m_zoomLabel->setText(zoomText());
    }
    if (m_zoomSlider != nullptr && !m_zoomSlider->dragging()) {
      m_zoomShows = true;
      m_zoomSlider->setValue(std::clamp(static_cast<double>(m_model.zoom()), m_zoomSlider->minValue(), m_zoomSlider->maxValue()));
      m_zoomShows = false;
    }
  }

  void ViewerWindow::fitCaption(Renderer& renderer, Node& caption, float available) {
    if (m_shareButton == nullptr) {
      return;
    }
    const float s = m_window.uiScale();
    const float reserve = 12.0F * Style::fontSizeCaption * 0.6F * s;
    const float buttons = m_zoomOut != nullptr && m_mode == Mode::Image ? 2.0F * Tokens::sizeControlS * s : 0.0F;
    // Print and Share stand in one row.
    Node* const send = m_printButton != nullptr ? m_shareButton->parent() : m_shareButton;
    const float extras = ((m_printButton != nullptr ? 2.0F : 1.0F) * Tokens::sizeControlM + Tokens::spaceP8) * s;
    Node* const history = m_undoButton != nullptr ? m_undoButton->parent() : nullptr;
    const float steps = history != nullptr ? (2.0F * Tokens::sizeControlM + Tokens::spaceP8) * s : 0.0F;
    const float full = caption.measure(renderer, {}).width + (buttons == 0.0F || m_zoomOut->visible() ? 0.0F : buttons)
        + (m_shareButton->visible() ? 0.0F : extras) + (history == nullptr || history->visible() ? 0.0F : steps);
    const float budget = available - reserve;
    if (buttons > 0.0F) {
      m_zoomOut->setVisible(full <= budget);
      m_zoomIn->setVisible(full <= budget);
    }
    const bool shared = full - buttons <= budget;
    send->setVisible(shared);
    m_shareButton->setVisible(shared);
    if (m_printButton != nullptr) {
      m_printButton->setVisible(shared);
    }
    if (history != nullptr) {
      history->setVisible(shared || full - buttons - extras <= budget);
    }
  }

  void ViewerWindow::zoomMenu() {
    // Of the caption, what had no room there. Full screen has none, and the keys.
    const bool steps = !m_window.fullscreen() && m_mode == Mode::Pdf && (m_undoButton == nullptr || !m_undoButton->parent()->visible());
    const bool send = !m_window.fullscreen() && (m_shareButton == nullptr || !m_shareButton->visible());
    if (!m_zoomLabel || !m_zoomOut || (m_zoomOut->visible() && !steps && !send)) {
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
    if (m_viewButton != nullptr && !m_viewButton->visible()) {
      add(6, "view.page-view");
    }
    if (send) {
      if (m_mode == Mode::Pdf) {
        add(5, "file.print");
      }
      add(4, "file.share");
    }
    if (steps) {
      add(7, "edit.undo");
      add(8, "edit.redo");
    }
    if (m_mode == Mode::Pdf && m_saveMore == nullptr) {
      add(9, "file.save-copy");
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
      case 7: window->commands().run("edit.undo"); break;
      case 8: window->commands().run("edit.redo"); break;
      case 9: window->commands().run("file.save-copy"); break;
      }
    }, AppWindow::ContextMenuOrigin::Button);
  }

  ViewerWindow::CaptionFit ViewerWindow::captionFit(float width) const {
    if (m_window.contentCards()) {
      return CaptionFit::All; // fitCaption() sees to the rest
    }
    const auto less = std::ranges::count_if(kCaptionSteps, [&](float step) { return width < step * m_window.uiScale(); });
    return static_cast<CaptionFit>(less == 0 && office() && width < kOfficeShare * m_window.uiScale() ? 1 : less);
  }

  void ViewerWindow::fitButtons(float width) {
    const bool redo = !office() || width >= kRedoFrom * m_window.uiScale();
    if (m_mode == Mode::Pdf && (m_captionFit != captionFit(width) || (m_undoButton != nullptr && redo != (m_redoButton != nullptr)))) {
      rebuild(kCaption);
    }
  }

  namespace {
    // A quiet button whose sign has the colour of something wrong.
    Button::ButtonPalette warningPalette() {
      const ColorSpec clear = clearColorSpec();
      const Button::ButtonStateColors rest{.bg = clear, .border = clear, .label = colorSpecFromRole(ColorRole::Danger)};
      Button::ButtonPalette p{.normal = rest, .hover = rest, .pressed = rest, .disabled = rest, .selected = rest};
      p.hover.bg = colorSpecFromRole(ColorRole::Fill1);
      p.pressed.bg = colorSpecFromRole(ColorRole::Fill2);
      return p;
    }
  } // namespace

  // Of the picture that shows, or of all it was opened with or lies beside.
  void ViewerWindow::makePdf() {
    if (m_mode != Mode::Image || !m_makePdf) {
      return;
    }
    if (m_folder.size() < 2 || m_makePdfButton == nullptr) {
      m_makePdf(m_folder.size() < 2 ? DocumentGroup{m_path} : m_folder);
      return;
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(m_makePdfButton, 0.0F, m_makePdfButton->height(), x, y);
    m_window.openContextMenu({{.id = 1, .label = i18n::tr("viewer.scans.make-one")},
                              {.id = 2, .label = i18n::tr("viewer.scans.make-all", "count", m_folder.size())}},
                             x, y,
                             [this, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
                               if (!alive.expired()) {
                                 m_makePdf(id == 1 ? DocumentGroup{m_path} : m_folder);
                               }
                             },
                             AppWindow::ContextMenuOrigin::Button);
  }

  std::unique_ptr<Node> ViewerWindow::buildCaption() {
    forgetCaptionEnd();
    const float s = m_window.uiScale();
    auto bar = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    const auto footnote = [s](std::string text) {
      return ui::label({.text = std::move(text), .fontSize = Style::fontSizeCaption * s,
                        .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1});
    };
    if (m_mode == Mode::Image && m_folder.size() > 1) {
      bar->addChild(footnote(i18n::tr("viewer.photo.position", "current", m_folderIndex + 1, "total", m_folder.size())));
    }
    const auto addShare = [&](Flex& to) {
      to.addChild(ui::button({.out = &m_shareButton, .glyph = std::string("share"), .glyphSize = Tokens::sizeSymbol * s,
                                .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("desk.share.title"),
                                .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = Tokens::sizeControlM * s,
                                .height = Tokens::sizeControlM * s,
                                .onClick = [this] { m_window.commands().run("file.share"); }}));
    };
    if (m_mode != Mode::Pdf && m_mode != Mode::Image) {
      return bar;
    }
    if (m_mode == Mode::Image) {
      bar->addChild(buildZoom(true));
      bar->addChild(ui::button({.out = &m_makePdfButton, .glyph = std::string("file-type-pdf"), .glyphSize = Tokens::sizeSymbol * s,
                                .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.scans.make"),
                                .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = Tokens::sizeControlM * s,
                                .height = Tokens::sizeControlM * s, .onClick = [this] { makePdf(); }}));
      addShare(*bar);
      return bar;
    }
    if (m_window.contentCards()) { // the header that holds them else is not there
      bar->addChild(buildHistory());
    }
    bar->addChild(ui::row({.flexGrow = 1.0F}));
    m_captionFit = captionFit(m_window.contentSize().first);
    if (const Sealed how = standing(m_seals); how != Sealed::None) {
      const bool bad = how >= Sealed::Altered;
      const Seal& last = m_seals.back();
      bar->addChild(ui::button({.out = &m_sealButton, .glyph = std::string(bad ? "alert-triangle" : "certificate"), .glyphSize = Tokens::sizeSymbol * s,
                                .variant = ButtonVariant::Ghost, .customPalette = bad ? std::optional(warningPalette()) : std::nullopt,
                                .tooltip = bad ? i18n::tr("viewer.seals.altered") : i18n::tr("viewer.seals.by", "name", last.name.empty() ? i18n::tr("viewer.seals.someone") : last.name),
                                .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = Tokens::sizeControlM * s,
                                .height = Tokens::sizeControlM * s, .onClick = [this] { openSeals(m_sealButton); }}));
    }
    // The narrowest windows have room for it or for the sign of Find; Office mode has that one among its tools.
    const bool tight = m_captionFit >= CaptionFit::NoShare;
    if ((isWord() || office()) && (!tight || m_office)) {
      bar->addChild(buildOfficeButton());
    }
    auto send = ui::row({.align = FlexAlign::Center});
    if (desk::PrintDialog::supported()) {
      send->addChild(ui::button({.out = &m_printButton, .glyph = std::string("printer"), .glyphSize = Tokens::sizeSymbol * s,
                                .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.commands.print"),
                                .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = Tokens::sizeControlM * s,
                                .height = Tokens::sizeControlM * s,
                                .onClick = [this] { m_window.commands().run("file.print"); }}));
    }
    addShare(*send);
    if (m_captionFit < CaptionFit::NoShare) {
      bar->addChild(std::move(send));
    } else {
      m_printButton = m_shareButton = nullptr;
    }
    bar->addChild(ui::button({.out = &m_findButton, .glyph = std::string("search"), .glyphSize = Tokens::sizeSymbol * s,
                              .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.commands.find"),
                              .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = Tokens::sizeControlM * s,
                              .height = Tokens::sizeControlM * s, .onClick = [this] { focusSearch(); }}));
    syncFindButton();
    bar->addChild(buildSave());
    return bar;
  }

  void ViewerWindow::syncFindButton() {
    if (m_findButton != nullptr) {
      m_findButton->setVisible(!office() && (m_window.sidebarOverlays() || !m_window.sidebarVisible()));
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
  std::unique_ptr<Node> ViewerWindow::buildNoteField(annot::Point at, float pageWidth) {
    const float s = m_window.uiScale();
    const float pad = Tokens::spaceP8 * s;
    const float w = std::min(240.0F * s, pageWidth);
    auto card = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .padding = pad,
                            .fill = colorSpecFromRole(ColorRole::Popover),
                            .radius = Style::scaledRadius(Tokens::radiusR12, s), .width = w});
    card->setBorder(colorSpecFromRole(ColorRole::Stroke), 0.5F * s);
    auto note = m_pendingNote->editor ? std::move(m_pendingNote->editor) : ui::input({
        .placeholder = i18n::tr("viewer.tools.note"),
        .onChange =
            [this](const std::string& text) {
              if (m_pendingNote) {
                m_pendingNote->text = text;
                updateTitle();
              }
            },
        .onSubmit = [this](const std::string&) { endNote(); },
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
      sheet->addChild(buildNoteField(m_pendingNote->at, sheet->width()));
    }
    m_window.invalidate();
  }

  void ViewerWindow::endNote(bool keep) {
    if (!m_pendingNote) {
      return;
    }
    const std::size_t page = m_pendingNote->page;
    const annot::Point at = m_pendingNote->at;
    const std::string text = std::exchange(m_pendingNote, std::nullopt)->text;
    if (keep && !text.empty()) {
      // The place of the note's icon, by its top left corner in the file.
      const RectF icon = toFile(page, {at.x, at.y, at.x + kNoteIcon, at.y + kNoteIcon});
      addMark(page, preview::kAnnotNote, kNoteRgb, annot::noteBody({icon.x0, icon.y0}, m_notes->author(), text));
    }
    if (m_noteCard != nullptr) {
      std::shared_ptr<Node> removed = m_noteCard->parent()->removeChild(std::exchange(m_noteCard, nullptr));
      m_window.input().forgetDetached();
      DeferredCall::callLater([removed] {}); // its field can be the caller
    }
    fillMarks(page);
    m_window.invalidate();
  }

  float ViewerWindow::pageAreaWidth() const { return m_areaWidth - besideWidth(m_areaWidth); }

  float ViewerWindow::pagesWidth(float paneWidth) const {
    return std::max(100.0F, paneWidth - besideWidth(paneWidth) - 2.0F * Tokens::componentPagePadding * m_window.uiScale());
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
      auto paper = ui::box({.fill = paperSpec(m_paper), .width = w, .height = h});
      paper->setParticipatesInLayout(false);
      sheet->addChild(std::move(paper));
      auto image = ui::image({.fit = ImageFit::Contain, .width = w, .height = h});
      if (lostPicture(renderer, m_pages[i])) {
        m_pages[i].requestedWidth = 0;
        requestSoon();
      }
      if (!m_swaps.contains(i) || !m_pages[i].texture.valid()) {
        freshenPicture(renderer, m_pages[i], i);
      }
      image->setParticipatesInLayout(false);
      m_pageImages[i] = image.get();
      sheet->addChild(std::move(image));
      dressImage(renderer, m_pageImages[i], i, m_pages[i], m_thumbs[i]);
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
        sheet->addChild(buildNoteField(m_pendingNote->at, w));
      }
      if (m_comment && m_comment->page == i) {
        if (auto card = buildComment(renderer, w, h)) {
          sheet->addChild(std::move(card));
        }
      }
      if (m_typing && m_typing->page == i) {
        sheet->addChild(buildTyping());
      }
      if (m_edit) {
        m_edit->build(i, *sheet);
      }
      if (m_word) {
        if (!m_wordEdit) {
          enterWord();
        }
        m_wordEdit->build(i, *sheet);
      }
      sheet->setOnPress([this, i, zoom, sheetArea](const InputArea::PointerData& d) {
        if (d.button == BTN_LEFT) {
          m_dragEdge.reset();
          m_drag = d.pressed ? std::optional(PageDrag{.page = i, .sceneX = d.sceneX, .sceneY = d.sceneY, .pressY = d.sceneY}) : std::nullopt;
          onPagePress(i, d.localX / zoom, d.localY / zoom, d.pressed, d.time);
          if (!d.pressed && m_held) {
            checkFile();
          }
        } else if (d.button == BTN_MIDDLE && m_scroll != nullptr && m_hscroll != nullptr) {
          m_pan = d.pressed ? std::optional<Pan>(Pan{.x = d.sceneX, .y = d.sceneY, .top = m_scroll->scrollOffset(),
                                                     .left = m_hscroll->scrollOffset()})
                            : std::nullopt;
          sheetArea->setCursorShape(d.pressed ? ::CursorShape::Grabbing
                                                : ::CursorShape::Text);
        }
      });
      sheet->setOnCancel([this] { endDrag(); });
      sheet->setOnMotion([this, i, zoom, sheetArea](const InputArea::PointerData& d) {
        if (m_pan && m_scroll != nullptr && m_hscroll != nullptr) {
          m_hscroll->setScrollOffset(m_pan->left - (d.sceneX - m_pan->x));
          m_scroll->setScrollOffset(m_pan->top - (d.sceneY - m_pan->y));
          return;
        }
        dragMoved(d.sceneX, d.sceneY);
        if (m_wordEdit) {
          const bool opens = (m_window.keyboardModifiers() & KeyMod::Ctrl) != 0 && linkAt(i, d.localX / zoom, d.localY / zoom) != nullptr;
          sheetArea->setCursorShape(opens ? ::CursorShape::Pointer : ::CursorShape::Text);
          m_wordEdit->motion(i, {d.localX / zoom, d.localY / zoom});
          return;
        }
        const bool onLink = (m_tool == Tool::Select || m_tool == Tool::Link) && !m_selecting && linkAt(i, d.localX / zoom, d.localY / zoom) != nullptr;
        const Mark* mark = m_tool == Tool::Select && !m_selecting ? markAt(i, d.localX / zoom, d.localY / zoom) : nullptr;
        const bool onNote = mark != nullptr && mark->kind == preview::kAnnotNote;
        if (m_tool == Tool::Form && m_formMaker) {
          sheetArea->setCursorShape(m_formMaker->cursor(i, {d.localX / zoom, d.localY / zoom}));
          m_formMaker->motion(i, {d.localX / zoom, d.localY / zoom});
          return;
        }
        const Field* field = m_tool == Tool::Select || wordOf(m_tool) == Word::Sign ? fieldAt(m_fields, i, d.localX / zoom, d.localY / zoom)
                                                                                    : nullptr;
        const bool onButton = field != nullptr && field->kind != Field::Kind::Text;
        const annot::Point at = toFile(i, annot::Point{d.localX / zoom, d.localY / zoom});
        const bool onPlace = hiding() && !m_hideDrag && m_hideView->over(i, at.x, at.y);
        const bool editing = m_edit && m_tool == Tool::Edit;
        sheetArea->setCursorShape(editing ? m_edit->cursor(i, {d.localX / zoom, d.localY / zoom})
                                  : onPlace || onLink || onNote || onButton ? ::CursorShape::Pointer : ::CursorShape::Text);
        hoverPage(i, d.localX / zoom, d.localY / zoom);
        if (editing) {
          m_edit->motion(i, {d.localX / zoom, d.localY / zoom});
          return;
        }
        onPageMotion(d.localX / zoom, d.localY / zoom, (m_window.keyboardModifiers() & KeyMod::Shift) != 0);
      });
      (spread != nullptr ? spread : column)->addChild(std::move(sheet));
    }
    hscroll->content()->addChild(std::move(columnNode));
    for (std::size_t i = 0; i < m_markLayers.size(); ++i) {
      fillMarks(i);
    }
    // Tiles of the old zoom stay, stretched, until the new ones are all there.
    for (auto it = m_tiles.begin(); it != m_tiles.end();) {
      Tile& tile = it->second;
      const RectF box = m_model.pageBox(tile.page);
      const auto width = static_cast<std::uint32_t>(std::lround((box.x1 - box.x0) * m_window.pixelScale()));
      const bool swaps = m_swaps.contains(tile.page);
      if (lostPicture(renderer, tile.px)) {
        tile.pageWidth = 0;
        requestSoon();
      }
      if ((tile.drawn != 0 ? tile.drawn : tile.pageWidth) != width) {
        tile.px.pixels.reset(); // never shown
        if (tile.px.next.valid()) {
          m_dropped.push_back(std::exchange(tile.px.next, {}));
        }
        if (tile.px.texture.valid()) {
          swapPage(tile.page);
          m_oldTiles.push_back(std::exchange(tile, {}));
        }
        it = m_tiles.erase(it);
        continue;
      }
      if (!swaps) {
        freshenPicture(renderer, tile.px, tile.page);
      }
      if (tile.px.texture.valid()) {
        tile.node = placeTile(tile);
        tile.node->setExternalTexture(renderer, tile.px.texture);
      }
      ++it;
    }
    for (Tile& tile : m_oldTiles) {
      if (!lostPicture(renderer, tile.px) && tile.px.texture.valid()) {
        tile.node = placeTile(tile);
        tile.node->setZIndex(-1);
        tile.node->setExternalTexture(renderer, tile.px.texture);
      }
    }
    hscroll->setOnScrollChanged([this](float offset) {
      m_hOffset = offset;
      followDrag();
    });
    hscroll->requestScrollToOffset(m_hOffset);
    m_hscroll = hscroll.get();
    m_column = column;
    scroll->content()->addChild(std::move(hscroll));
    // The end of the last page comes out from under the bars.
    scroll->content()->addChild(ui::node({.height = barSpace(true)})); // the end of the last page can clear the strip too
    scroll->setOnScrollChanged([this](float) {
      if (m_scroll->scrollTarget() != m_aheadFrom) {
        m_ahead.reset(); // another way was taken
      }
      onScroll();
      m_window.invalidate();
    });
    scroll->setOnPinch([this](const InputArea::PinchData& data) { pinch(data); });
    scroll->setAxisFilter([this](const InputArea::PointerData& data) { return wheelZoom(data); });
    m_scroll = scroll.get();
    m_restoreScroll = m_scrollOffset > 0.0F || !m_savedView; // a file nobody scrolled in is remembered too
    if (std::exchange(m_columnSettles, false) && !m_pinchScale) {
      settleColumn();
    }
    // A render reply can build the pages again in the middle of a pinch or a spring.
    showColumn();
    return scroll;
  }

  std::unique_ptr<Node> ViewerWindow::buildSearch() {
    forgetSidebar();
    return m_mode == Mode::Pdf ? buildSearchField() : nullptr;
  }

  std::unique_ptr<Node> ViewerWindow::buildSearchField() {
    const float s = m_window.uiScale();
    const bool tools = m_searchOnTop; // it finds them too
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
        .placeholder = i18n::tr(tools && office() ? "viewer.office.search" : "viewer.search.placeholder"),
        .height = tools ? Tokens::sizeControlM : Tokens::sizeControlL,
        .scale = m_window.uiScale(),
        .value = m_searchText,
        .onChange =
            [this](const std::string& text) {
              search(text);
              showToolHits();
            },
        .onSubmit = [this](const std::string&) {
          moveHit((m_loop.wayland().keyboardModifiers() & KeyMod::Shift) == 0);
        },
        .onKeyEvent = [this](std::uint32_t sym, std::uint32_t) {
          if (toolHitKey(sym)) {
            return true;
          }
          if (sym != XKB_KEY_Escape) {
            return false;
          }
          if (m_searchText.empty()) {
            if (m_searchOnTop && m_wordEdit) {
              m_wordEdit->focus();
              return true;
            }
            return m_window.closeSidebarOverlay();
          }
          m_searchInput->setValue("");
          search("");
          dropToolHits();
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
    if (arranging()) {
      return m_pagesView->buildSidebar(width);
    }
    auto column = ui::column({.out = &m_sidebarColumn, .align = FlexAlign::Stretch,
                              .gap = Tokens::spaceP8 * m_window.uiScale(), .flexGrow = 1.0F});
    m_sidebarWidth = width;
    fillSidebarList(renderer);
    return column;
  }

  std::vector<ViewerWindow::SidebarView> ViewerWindow::sidebarViews() const {
    std::vector<SidebarView> views{SidebarView::Pages};
    if (hasChapters()) {
      views.push_back(SidebarView::Outline);
    }
    views.push_back(SidebarView::Notes); // from the start: nothing moves when the first mark is made
    if (!m_searchText.empty()) {
      views.push_back(SidebarView::Results);
    }
    return views;
  }

  SidebarSections::Section ViewerWindow::sectionOf(SidebarView view) {
    switch (view) {
    case SidebarView::Outline: return {.symbol = "list", .name = i18n::tr("viewer.sidebar.outline")};
    case SidebarView::Notes: return {.symbol = "message", .name = i18n::tr("viewer.sidebar.notes")};
    case SidebarView::Results: return {.symbol = "search", .name = i18n::tr("viewer.sidebar.results")};
    case SidebarView::Pages: break;
    }
    return {.symbol = "files", .name = i18n::tr("viewer.sidebar.pages")};
  }

  SidebarSections ViewerWindow::sidebarSections() const {
    if (m_mode != Mode::Pdf) {
      return {.sections = {{.symbol = "files", .name = i18n::tr("viewer.tabs.documents")}}};
    }
    if (arranging()) { // the sidebar is that task's own
      return {.sections = {sectionOf(SidebarView::Pages)}};
    }
    SidebarSections out;
    const std::vector<SidebarView> views = sidebarViews();
    for (const SidebarView view : views) {
      out.sections.push_back(sectionOf(view));
    }
    out.selected = static_cast<std::size_t>(std::ranges::find(views, m_sidebarView) - views.begin());
    return out;
  }

  void ViewerWindow::chooseSection(std::size_t section) {
    if (const std::vector<SidebarView> views = sidebarViews(); section < views.size()) {
      setSidebarView(views[section]);
    }
  }

  void ViewerWindow::fillSidebarList(Renderer& renderer) {
    if ((m_sidebarView == SidebarView::Outline && !hasChapters()) || (m_sidebarView == SidebarView::Notes && !m_notes)) {
      m_sidebarView = SidebarView::Pages;
    }
    std::vector<SidebarView> views = sidebarViews();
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
        // Four words do not fit beside each other, and in a narrow window neither do two.
        const bool symbols = views.size() > 3 || m_sidebarWidth < std::max(160.0F, 58.0F * static_cast<float>(views.size())) * m_window.uiScale();
        for (const SidebarView v : views) {
          SidebarSections::Section face = sectionOf(v);
          options.push_back(symbols ? ui::SegmentedOption{.glyph = std::move(face.symbol), .tooltip = std::move(face.name)}
                                    : ui::SegmentedOption{.label = std::move(face.name)});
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
      auto list = m_sidebarView == SidebarView::Outline ? m_chapters->buildList(m_sidebarWidth)
                  : m_sidebarView == SidebarView::Notes ? m_notes->buildList(m_sidebarWidth)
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
    m_window.refreshSidebarStrip();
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
                                   m_window.sidebarChosen();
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
      auto thumb = ui::inputArea({.acceptedButtons = InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}), .width = w, .height = h,
                                  .onMotion = [this](const InputArea::PointerData& d) { thumbMotion(d); },
                                  .onPress = [this, i](const InputArea::PointerData& d) { thumbPress(i, d); }});
      auto paper = ui::box({.fill = paperSpec(m_paper), .width = w, .height = h});
      paper->setParticipatesInLayout(false);
      thumb->addChild(std::move(paper));
      auto image = ui::image({.fit = ImageFit::Contain, .width = w, .height = h});
      if (lostPicture(renderer, m_thumbs[i])) {
        m_thumbs[i].requestedWidth = 0;
        requestSoon();
      }
      freshenPicture(renderer, m_thumbs[i], thumbKey(i));
      image->setParticipatesInLayout(false);
      m_thumbImages[i] = image.get();
      thumb->addChild(std::move(image));
      dressImage(renderer, m_thumbImages[i], i, m_thumbs[i], m_thumbs[i]);
      // Over the picture, which reaches to the edge and would hide it.
      auto frame = ui::box({.border = colorSpecFromRole(shown ? ColorRole::Accent : ColorRole::Separator),
                            .borderWidth = shown ? 2.0F * s : 1.0F, .width = w, .height = h});
      frame->setParticipatesInLayout(false);
      m_thumbFrames[i] = frame.get();
      thumb->addChild(std::move(frame));
      thumb->addChild(buildThumbChoice(i, w, h));
      scroll->content()->addChild(std::move(thumb));
    }
    scroll->setOnScrollChanged([this](float) { requestThumbs(); });
    scroll->content()->addChild(ui::box({.out = &m_thumbLine, .fill = colorSpecFromRole(ColorRole::Accent), .radius = 1.5F * s, .width = kThumbWidth * s,
                                         .height = 3.0F * s, .visible = false, .participatesInLayout = false}));
    if (current < m_thumbFrames.size()) {
      scroll->requestScrollIntoView(m_thumbFrames[current]);
    }
    m_thumbScroll = scroll.get();
    return scroll;
  }

  void ViewerWindow::setTool(Tool tool) {
    if (m_word && tool != Tool::Select) {
      return; // the tools work on a PDF
    }
    const Word before = wordOf(m_tool);
    const std::size_t shown = currentPage();
    const bool flowed = flows();
    const auto [readPage, readDown] = flowed ? flowPlace() : readingAt();
    const Tool last = std::exchange(m_tool, tool);
    if (last == Tool::Form && tool != last && m_formMaker) {
      m_formMaker->stop();
    }
    const Word word = wordOf(tool);
    if (word == Word::Pages && before != word) {
      if (!m_pagesView) {
        enterPages();
      }
      m_pagesView->start(m_model.pageCount(), shown);
      lendThumbs();
    }
    if (word == Word::Hide && before != word) {
      if (!m_hideView) {
        enterHide();
      }
    } else if (before == Word::Hide && word != before && m_hideView) {
      m_hideView->stop();
    }
    if (before == Word::Edit && word != before && m_edit) {
      m_edit->stop();
    }
    if (word == Word::Mark) {
      m_markTool = tool;
      if (tool <= Tool::Strike) {
        m_wordTool = tool;
      } else if (tool >= Tool::Draw && tool <= Tool::Circle) {
        m_drawTool = tool;
      }
    } else if (word == Word::Sign && tool != Tool::Form) { // a form is made once, and filled in after that
      m_signTool = tool;
    }
    m_hideDrag.reset();
    if (tool != last && (tool == Tool::Link || last == Tool::Link)) {
      refreshMarks();
    }
    finishTyping();
    hideGhost();
    dropShape();
    clearSelection();
    endNote();
    closeComment();
    if (word == Word::Read && before != word && m_comparison != nullptr && m_comparison->list() == nullptr) {
      m_comparison->again();
    }
    if (std::exchange(m_fieldFocus, 0) != 0 || (word != before && !m_fields.empty())) {
      refreshMarks();
    }
    if ((word != before && (word == Word::Sign || before == Word::Sign)) || (tool != last && (tool == Tool::Form || last == Tool::Form))) {
      showPlaces();
      lookForPlaces();
      refreshFilled();
    }
    if (word != Word::Sign && m_stamp) {
      const std::size_t page = m_stamp->page;
      m_stamp.reset();
      fillMarks(page);
    }
    if (word != before && (word == Word::Pages || before == Word::Pages)) {
      if (before == Word::Pages) {
        takeThumbs();
        m_restorePage = shown;
      }
      rebuild(kPages | kSidebar);
    } else if (word != before && (word == Word::Hide || before == Word::Hide)) {
      refreshMarks();
      m_hideShown = m_areaWidth >= kHideBeside * m_window.uiScale();
      rebuild(kPages);
    }
    if (word != before) {
      turnFlow(flowed, readPage, readDown);
    }
    if (word == Word::Hide && before != word) {
      m_hideView->start();
    }
    if (word == Word::Edit && before != word) {
      if (!m_edit) {
        enterEdit();
        for (std::size_t i = 0; i < m_markLayers.size(); ++i) {
          if (m_markLayers[i] != nullptr) {
            m_edit->build(i, *m_markLayers[i]->parent());
          }
        }
      }
      m_edit->start();
    }
    if (tool == Tool::Form && last != tool) {
      if (!m_formMaker) {
        enterForm();
      }
      refreshMarks();
      m_formMaker->start();
    }
    refreshBars();
    if (tool == Tool::Sign) {
      // The bar that the popover stands on is built first.
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        if (m_tool == Tool::Sign) {
          armSignature();
        }
      });
    }
    m_window.invalidate();
  }

  void ViewerWindow::setWord(Word word) {
    if (m_mode == Mode::Pdf && word != wordOf(m_tool)) {
      setTool(word == Word::Read ? Tool::Select : word == Word::Mark ? m_markTool : word == Word::Sign ? m_signTool : word == Word::Hide ? Tool::Hide : word == Word::Edit ? Tool::Edit : Tool::Arrange);
    }
  }

  void ViewerWindow::onPagePress(std::size_t page, float x, float y, bool pressed, std::uint32_t time) {
    if (m_wordEdit) {
      const auto keys = m_window.keyboardModifiers();
      m_wordEdit->press(page, {x, y}, pressed, time, (keys & KeyMod::Shift) != 0, (keys & KeyMod::Ctrl) != 0);
      return;
    }
    if (pressed) {
      m_closedComment = m_comment ? m_comment->id : 0;
      closeComment();
    }
    if (pressed) {
      finishTyping();
    }
    if (m_stamp && stampPress(page, x, y, pressed)) {
      return;
    }
    switch (m_tool) {
    case Tool::Edit:
      m_edit->press(page, {x, y}, pressed, time);
      break;
    case Tool::Form:
      m_formMaker->press(page, {x, y}, pressed, (m_window.keyboardModifiers() & KeyMod::Shift) != 0);
      break;
    case Tool::Arrange:
      break; // the pages do not show
    case Tool::Hide:
      if (m_hideView) {
        hidePress(page, x, y, pressed);
      }
      break;
    case Tool::Link: hidePress(page, x, y, pressed); break;
    case Tool::Select:
    case Tool::Highlight:
    case Tool::Underline:
    case Tool::Strike:
      if (pressed) {
        pressSelect(page, x, y, time);
      } else if (m_selecting) {
        m_selecting = false;
        // A click with no drag on a link follows it.
        const bool clicked = m_selection && m_lastClick.count == 1 && std::abs(x - m_selection->x0) <= 2.0F &&
                             std::abs(y - m_selection->y0) <= 2.0F;
        // A press on a box of a form fills it in, whatever word is in hand.
        if (const Field* field = m_tool == Tool::Select && clicked ? fieldAt(m_fields, page, m_selection->x0, m_selection->y0) : nullptr;
            field != nullptr && !(field->kind == Field::Kind::Signature && !field->value.empty())) {
          m_selection.reset();
          fillMarks(page);
          const std::uint32_t id = field->id;
          setTool(Tool::Type);
          pressField(*fieldById(id));
          return;
        }
        if (const Seal* seal = m_tool == Tool::Select && clicked ? sealAt(page, m_selection->x0, m_selection->y0) : nullptr) {
          m_selection.reset();
          fillMarks(page);
          showSealAt(page, seal->box);
          return;
        }
        const PageLink* link = m_tool == Tool::Select && clicked ? linkAt(page, m_selection->x0, m_selection->y0) : nullptr;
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
        // A click on a mark with a tool that marks words offers its colours and its removal.
        if (const Mark* mark = m_tool != Tool::Select && clicked ? markAt(page, x, y) : nullptr;
            mark != nullptr && !markColors(mark->kind).empty()) {
          m_selection.reset();
          fillMarks(page);
          markMenu(page, Mark(*mark), x, y);
          return;
        }
        m_markOnSelect = m_tool != Tool::Select;
        dragSelect(x, y);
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
          const std::uint64_t ink = keepInk({.page = m_strokePage, .stroke = m_stroke, .rgb = markColor(preview::kAnnotInk).rgb, .pen = penWidth()});
          annot::Stroke stroke = m_stroke;
          for (annot::Point& p : stroke) {
            p = toFile(m_strokePage, p);
          }
          change({.msg = {.op = preview::op::AnnotAdd, .a = static_cast<std::uint32_t>(m_strokePage), .b = preview::kAnnotInk,
                          .c = markColor(preview::kAnnotInk).rgb},
                  .body = annot::inkBody({std::move(stroke)}, penWidth())},
                 [this, ink](std::uint32_t) { inkTaken(ink); }, [this, ink](std::uint32_t) { inkDropped(ink); });
        }
        m_stroke.clear();
        fillMarks(m_strokePage);
        m_window.invalidate();
      }
      break;
    case Tool::Arrow:
    case Tool::Line:
    case Tool::Square:
    case Tool::Circle: shapePress(page, x, y, pressed); break;
    case Tool::Type:
    case Tool::Tick:
    case Tool::Sign:
      signPress(page, x, y, pressed, time);
      break;
    }
  }

  void ViewerWindow::onPageMotion(float x, float y, bool even) {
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
    if (m_shapeFocus && m_shapeFocus->drag != ShapeFocus::Drag::None) {
      shapeMotion(x, y, even);
      return;
    }
    if (m_tool == Tool::Draw && m_drawing) {
      // Points closer than half a point add nothing to the stroke.
      if (const auto& last = m_stroke.back(); std::hypot(x - last.x, y - last.y) >= 0.5F && m_stroke.size() < 8192) {
        m_stroke.push_back({x, y});
        if (m_strokePage < m_markLayers.size() && m_markLayers[m_strokePage] != nullptr) {
          addInkSegment(m_markLayers[m_strokePage], m_stroke[m_stroke.size() - 2], m_stroke.back(), penWidth(), markColor(preview::kAnnotInk).rgb);
        }
        m_window.invalidate();
      }
    } else if (m_tool == Tool::Hide || m_tool == Tool::Link) {
      hideMotion(x, y);
    } else if (m_selecting) {
      dragSelect(x, y);
    }
  }

  bool ViewerWindow::stampPress(std::size_t page, float x, float y, bool pressed) {
    StampFocus& st = *m_stamp;
    if (!pressed) {
      if (st.drag == StampFocus::Drag::None) {
        return false;
      }
      st.drag = StampFocus::Drag::None;
      const bool fresh = std::exchange(st.fresh, false);
      if (st.box.x0 != st.at.x0 || st.box.y0 != st.at.y0 || st.box.x1 != st.at.x1) {
        moveStamp(st.box);
      } else if (!fresh && st.kind == preview::kAnnotText) {
        if (const Mark* mark = markAt(page, x, y); mark != nullptr && mark->id == st.id) {
          beginTyping(page, *mark); // a press on words already taken up changes them
        }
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

  void ViewerWindow::rerenderPage(std::size_t page) {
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
      swapPage(page);
    }
    requestVisiblePages();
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
    endNote();
    finishTyping();
    if (m_edit) {
      m_edit->finish();
    }
    if (m_fresh && !to.at) {
      choosePlace(std::move(then));
      return;
    }
    if (!unsaved() && !to.at) {
      if (then) {
        then();
      }
      return;
    }
    if (m_saving || m_lost || writing() || !m_helper || !m_helper->alive()) {
      saveLater(to, std::move(then));
      return;
    }
    // A temp file next to the original, renamed over it once complete: a failed save leaves the original intact.
    // The real file behind a symlink is the one replaced; the link stays a link.
    std::error_code ec;
    std::filesystem::path target = std::filesystem::canonical(m_path, ec);
    struct stat st{};
    if (to.at) {
      target = std::filesystem::canonical(to.at->parent_path(), ec) / to.at->filename();
      if (!ec && stat(target.c_str(), &st) != 0) {
        st = {.st_mode = 0644, .st_uid = geteuid(), .st_gid = getegid()};
      }
    } else if (ec == std::errc::no_such_file_or_directory && m_file && fstat(m_file->fd(), &st) == 0) {
      // Deleted or moved while it was open: it is written again.
      target = std::filesystem::canonical(m_path.parent_path(), ec) / m_path.filename();
    } else if (!ec && stat(target.c_str(), &st) != 0) {
      ec.assign(errno, std::generic_category());
    }
    if (ec) {
      sayNotSaved(ec.message().c_str());
      return;
    }
    if (!to.copy && !to.at) {
      if (const auto other = otherVersion(target, to.over)) {
        askChanged(*other, std::move(then));
        return;
      }
    }
    std::string tmp = (target.parent_path() / ("." + target.filename().string() + ".XXXXXX")).string();
    const int fd = mkostemp(tmp.data(), O_CLOEXEC);
    if (fd < 0) {
      sayNotSaved(std::strerror(errno));
      return;
    }
    // Same mode and owner as the original (mkostemp makes 0600); the owner change works only for our own files.
    (void)fchmod(fd, st.st_mode & 07777);
    (void)fchown(fd, st.st_uid, st.st_gid);
    // The request takes the fd along; this copy is for the fsync once the helper reports done.
    auto temp = std::make_shared<SaveTemp>(fcntl(fd, F_DUPFD_CLOEXEC, 0), tmp);
    m_saving = m_stepEnds = true;
    m_helper->request(
        {.op = preview::op::Save}, fd,
        [this, temp, target, to, then = std::move(then), document = m_document](const preview::HelperReply& reply) {
          if (reply.msg.op == 0) {
            m_saving = false;
            if (m_losses.saves > 1) {
              sayNotSaved("the document reader ended twice over it");
            } else {
              saveLater(to, then);
            }
            return;
          }
          const bool saved = reply.msg.op == preview::op::Saved;
          const auto depth = holdDepth(); // replies come in order: this is what the file holds
          auto placed = std::make_shared<Placed>();
          // fsync and rename block for 100s of ms under disk load: they run on the file-op thread.
          andromeda::runFileOpAsync(
              [temp, target, to, placed, saved] {
                // Over the person's file, the new one keeps its tags and access list.
                const bool written = saved && temp->keep >= 0 && (to.copy || to.at || keepAttributes(target, temp->keep))
                    && fsync(temp->keep) == 0;
                if (temp->keep >= 0) {
                  close(std::exchange(temp->keep, -1));
                }
                if (!written) {
                  return false; // `temp` removes its file
                }
                const std::string part = std::exchange(temp->path, {});
                // The helper took a while to write: the file is compared again right before it is replaced.
                *placed = to.copy ? placeBeside(part, target)
                    : to.at       ? placeOver(part, target, FileId::read(target)) // the file dialog asked about another one there
                                  : placeOver(part, target, to.over);
                return placed->ok();
              },
              [this, alive = std::weak_ptr<bool>(m_alive), copy = to.copy || to.at, placed, depth, then, document](bool ok) {
                if (alive.expired() || document != m_document) {
                  return;
                }
                m_saving = false;
                m_losses.saves = 0;
                m_savedHere = m_savedHere || ok;
                if (!ok) {
                  checkFile(); // what others wrote during the save was left alone until now
                  if (placed->other) {
                    askChanged(*placed->other, then);
                    return;
                  }
                  sayNotSaved();
                  return;
                }
                if (copy) {
                  // The tab goes on with the copy: later saves go there, and the changed file is left alone.
                  const std::filesystem::path was = std::exchange(m_path, placed->path);
                  follow();
                  if (std::exchange(m_fresh, false)) {
                    dropNew(m_state, was);
                  }
                  m_documentKey = documentKey(m_path);
                  if (m_kept) {
                    m_kept->forget();
                    m_kept = std::make_unique<UnsavedChanges>(unsavedFolder(m_state) / m_documentKey);
                    m_keptCount = 0;
                  }
                  m_savedView.reset();
                  saveViewState();
                  rebuild(kAllParts); // the sidebar names the file too
                }
                m_identity = placed->file;
                checkFile();
                if (!m_lost || m_savedDepth) { // else changes wait for the next helper
                  m_savedDepth = *depth;
                }
                kLog.info("saved {}", m_path.string());
                keepUnsaved();
                updateTitle();
                if (then && !unsaved()) {
                  then(); // this document may be closed now
                  return;
                }
                saveWaiting();
              }
          );
        }
    );
    close(fd);
  }

  void ViewerWindow::sayNotSaved(const char* why) {
    kLog.warn("saving {} failed: {}", m_path.string(), why);
    m_waitingSave.reset();
    m_losses.saves = 0;
    if (m_toast) {
      m_toast(i18n::tr("viewer.save.failed"), {}, {});
    }
  }

  void ViewerWindow::askChanged(const FileId& other, std::function<void()> then) {
    kLog.info("asking: {} changed on disk", m_path.string());
    m_told = other;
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
    endNote();
    finishTyping();
    if (m_edit) {
      m_edit->finish();
    }
    if (!unsaved() && !m_encrypted) {
      const int fd = ::open(m_path.c_str(), O_RDONLY | O_CLOEXEC);
      if (fd < 0) {
        kLog.warn("cannot read {}: {}", m_path.string(), std::strerror(errno));
      }
      ready(fd < 0 ? nullptr : std::make_shared<preview::SharedFd>(fd));
      return;
    }
    // The file on disk stays as it is: the helper writes the document into a file without a name.
    std::error_code ec;
    std::string tmp = (std::filesystem::temp_directory_path(ec) / "andromeda-viewer.XXXXXX").string();
    const int fd = ec ? -1 : mkostemp(tmp.data(), O_CLOEXEC);
    if (fd < 0) {
      kLog.warn("cannot copy {}: {}", m_path.string(), ec ? ec.message() : std::strerror(errno));
      ready(nullptr);
      return;
    }
    unlink(tmp.c_str());
    auto copy = std::make_shared<preview::SharedFd>(fcntl(fd, F_DUPFD_CLOEXEC, 0));
    m_stepEnds = true;
    m_helper->request({.op = preview::op::Save, .a = 1}, fd,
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
    syncHistory();
    syncSave();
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
                        m_discard = true;
                        close();
                      }},
                     {.text = i18n::tr("common.actions.cancel"), .onClick = [this] { m_window.dismissSheet(); }}}},
        [this] { m_window.dismissSheet(); });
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
    } else if (m_noOffice) {
      action = ui::button({.text = i18n::tr("viewer.office.get"), .variant = ButtonVariant::Primary, .onClick = [this] { getOffice(); }});
    } else {
      action = ui::button({.text = i18n::tr("viewer.commands.open"),
                           .variant = m_mode == Mode::Empty ? ButtonVariant::Primary : ButtonVariant::Default,
                           .onClick = [this] { m_window.commands().run("file.open"); }});
    }
    return ui::emptyState({.glyph = locked ? "lock" : "file", .title = title, .body = caption,
                           .titleEllipsize = TextEllipsize::Middle, .action = std::move(action), .scale = s});
  }

} // namespace viewer
