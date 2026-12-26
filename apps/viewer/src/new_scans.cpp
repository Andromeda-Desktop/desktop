#include "new_scans.h"

#include "annotations.h"
#include "app/app_loop.h"
#include "core/deferred_call.h"
#include "core/files/directory_scanner.h"
#include "core/log.h"
#include "new_file.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <glib.h>
#include <string>
#include <unistd.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr std::chrono::seconds kPatience{60};

    // A document without a page yet.
    std::vector<std::uint8_t> emptyPdf() {
      std::string pdf = "%PDF-1.7\n";
      const std::size_t first = pdf.size();
      pdf += "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n";
      const std::size_t second = pdf.size();
      pdf += "2 0 obj\n<< /Type /Pages /Kids [] /Count 0 >>\nendobj\n";
      const std::size_t table = pdf.size();
      pdf += std::format("xref\n0 3\n0000000000 65535 f \n{:010} 00000 n \n{:010} 00000 n \ntrailer\n<< /Size 3 /Root 1 0 R >>\nstartxref\n{}\n%%EOF\n",
                         first, second, table);
      return {pdf.begin(), pdf.end()};
    }
  } // namespace

  NewScans::NewScans(AppLoop& loop, std::vector<std::filesystem::path> pictures, std::filesystem::path target, Done done)
      : m_loop(loop), m_pictures(std::move(pictures)), m_target(std::move(target)), m_done(std::move(done)) {}

  NewScans::~NewScans() {
    if (m_helper) {
      m_loop.removeSource(m_helper.get());
      DeferredCall::callLater([old = std::shared_ptr<preview::HelperClient>(std::move(m_helper))] {});
    }
  }

  std::vector<std::filesystem::path> NewScans::picturesIn(const std::filesystem::path& folder) {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
      if (entry.is_regular_file(ec) && !entry.path().filename().string().starts_with('.') && DirectoryScanner::isImagePath(entry.path())) {
        out.push_back(entry.path());
      }
    }
    std::ranges::sort(out, [](const auto& a, const auto& b) { return StringUtils::naturalCaseInsensitiveLess(a.filename().string(), b.filename().string()); });
    return out;
  }

  std::filesystem::path NewScans::place(const std::vector<std::filesystem::path>& pictures, bool wholeFolder) {
    if (pictures.empty()) {
      return {};
    }
    const std::filesystem::path folder = pictures.front().parent_path();
    const std::string name = pictures.size() == 1 && !wholeFolder ? pictures.front().stem().string() : folder.filename().string();
    std::filesystem::path in = wholeFolder && folder.has_parent_path() ? folder.parent_path() : folder;
    if (access(in.c_str(), W_OK | X_OK) != 0) {
      const char* documents = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
      in = documents != nullptr ? documents : g_get_home_dir();
    }
    return freeName(in / ((name.empty() ? "Scans" : name) + ".pdf"));
  }

  void NewScans::start() {
    const int fd = annot::sealedMemfd(emptyPdf());
    if (fd >= 0) {
      m_empty = std::make_shared<preview::SharedFd>(fd);
      m_helper = preview::HelperClient::start(preview::HelperKind::Pdf, std::format("/proc/{}/fd/{}", getpid(), fd), kPatience);
    }
    if (!m_helper) {
      end({});
      return;
    }
    m_loop.addSource(m_helper.get());
    m_helper->request({.op = preview::op::Info}, [](const preview::HelperReply&) {});
    next();
  }

  void NewScans::next() {
    if (m_at == m_pictures.size()) {
      m_in > 0 ? save() : end({});
      return;
    }
    const std::filesystem::path& path = m_pictures[m_at++];
    // The pages are drawn by the window that opens the file.
    const preview::HelperMsg msg{.op = preview::op::PagesIn, .a = m_in, .d = 3};
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    std::array<std::uint8_t, 3> start{};
    if (fd >= 0 && pread(fd, start.data(), start.size(), 0) == static_cast<ssize_t>(start.size()) && start == std::array<std::uint8_t, 3>{0xFF, 0xD8, 0xFF}) {
      put(msg, fd); // a photo goes in as it is
      close(fd);
      return;
    }
    if (fd >= 0) {
      close(fd);
    }
    constexpr std::uint32_t kLargest = 5000; // px of a side: 420 dots per inch on A4
    m_decoder.request(path.string(), kLargest, kLargest, [this, msg, path, alive = std::weak_ptr<bool>(m_alive)](const preview::Pixels& pixels) {
      if (alive.expired()) {
        return;
      }
      const std::size_t row = static_cast<std::size_t>(pixels.width) * 4;
      if (pixels.width == 0 || pixels.height == 0 || pixels.stride < row
          || pixels.bytes.size() < static_cast<std::size_t>(pixels.stride) * (pixels.height - 1) + row) {
        kLog.warn("{} is no picture", path.string());
        next();
        return;
      }
      std::vector<std::uint8_t> packed;
      packed.reserve(row * pixels.height);
      for (std::uint32_t y = 0; y < pixels.height; ++y) {
        const auto line = pixels.bytes.subspan(static_cast<std::size_t>(y) * pixels.stride, row);
        packed.insert(packed.end(), line.begin(), line.end());
      }
      preview::HelperMsg sized = msg;
      sized.b = pixels.width;
      sized.c = pixels.height;
      const int body = annot::sealedMemfd(packed);
      put(sized, body);
      if (body >= 0) {
        close(body);
      }
    });
  }

  void NewScans::put(preview::HelperMsg msg, int fd) {
    m_helper->request(msg, fd, [this, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
      if (alive.expired()) {
        return;
      }
      if (reply.msg.op == 0) { // the helper is gone
        end({});
        return;
      }
      m_in += reply.msg.op == preview::op::EditReply ? reply.msg.b : 0;
      next();
    });
  }

  void NewScans::save() {
    const std::shared_ptr<NewFile> file = NewFile::at(m_target);
    if (!file) {
      kLog.warn("cannot write {}: {}", m_target.string(), std::strerror(errno));
      end({});
      return;
    }
    m_helper->request({.op = preview::op::Save, .a = 1}, file->fd(), [this, file, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
      if (alive.expired()) {
        return;
      }
      NewFile::finish(file, reply.msg.op == preview::op::Saved, [this, alive](bool ok) {
        if (!alive.expired()) {
          end(ok ? m_target : std::filesystem::path{});
        }
      });
    });
  }

  void NewScans::end(const std::filesystem::path& path) {
    kLog.info("scans: {} of {} pictures in a new file", m_in, m_pictures.size());
    // This may go with the call.
    const Done done = std::move(m_done);
    done(path, m_pictures.size() - std::min<std::size_t>(m_in, m_pictures.size()));
  }

} // namespace viewer
