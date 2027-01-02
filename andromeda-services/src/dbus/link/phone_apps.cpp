#include "dbus/link/phone_apps.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "core/process/process.h"
#include "dbus/session_bus.h"
#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <ranges>
#include <sdbus-c++/IProxy.h>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("phone-apps");

  constexpr auto kLinkInterface = "org.andromeda.Link1";
  constexpr std::string_view kFeature = "apps";
  constexpr const char* kIndex = "/Apps/.index.json";
  constexpr std::uint32_t kChunk = 1024 * 1024; // the most ReadFile gives
  constexpr std::size_t kMaxIndex = 8 * 1024 * 1024;
  constexpr std::uint64_t kMaxApp = 8ULL * 1024 * 1024 * 1024;
  constexpr std::size_t kLeastLetters = 3;

  void removeFolder(const fs::path& folder) {
    BlockingPool::instance().run([folder] {
      std::error_code ignored;
      fs::remove_all(folder, ignored);
    });
  }

  // Why the phone did not give what was asked of it.
  PhoneApps::Access refusal(const sdbus::Error& error) {
    kLog.warn("{}: {}", std::string(error.getName()), error.getMessage());
    if (error.getName() != "org.andromeda.Link1.Error.Refused") {
      return PhoneApps::Access::Failed;
    }
    const std::string why = error.getMessage();
    return why == "not-allowed"                   ? PhoneApps::Access::Off
        : why == "not-found" || why == "update"   ? PhoneApps::Access::TooOld
                                                  : PhoneApps::Access::Failed;
  }

  using nlohmann::json;

  // A value of another type than expected reads as absent.
  std::string text(const json& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
  }

  std::uint64_t number(const json& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_number_unsigned() ? it->get<std::uint64_t>() : 0;
  }

  std::string trimmed(std::string_view text) {
    constexpr std::string_view kSpace = " \t\r\n";
    const auto from = text.find_first_not_of(kSpace);
    return from == std::string_view::npos ? std::string()
                                          : std::string(text.substr(from, text.find_last_not_of(kSpace) - from + 1));
  }

  bool nameChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
  }
} // namespace

namespace android {

  bool validPackage(std::string_view name) {
    return name.size() <= 255 && name.contains('.') && !name.starts_with('.') && !name.ends_with('.')
        && !name.contains("..") && std::ranges::all_of(name, nameChar);
  }

  bool validApkName(std::string_view name) {
    return name.size() <= 200 && name.ends_with(".apk") && !name.starts_with('.')
        && std::ranges::all_of(name, [](char c) { return nameChar(c) || c == '-'; });
  }

  std::optional<std::vector<PhoneApp>> parsePhoneApps(std::string_view source) {
    const json root = json::parse(source, nullptr, false);
    if (!root.is_object() || !root.contains("apps")) {
      return std::nullopt;
    }
    std::vector<PhoneApp> apps;
    for (const json& object : root["apps"].is_array() ? root["apps"] : json::array()) {
      if (!object.is_object() || !validPackage(text(object, "package"))) {
        continue;
      }
      PhoneApp app{
          .package = text(object, "package"),
          .name = trimmed(text(object, "name")),
          .version = text(object, "version"),
          .versionCode = number(object, "version_code"),
          .bytes = number(object, "bytes"),
          .chips = {},
      };
      if (app.name.empty()) {
        app.name = app.package;
      }
      if (const auto code = object.find("code"); code != object.end() && code->is_object()) {
        for (const auto& [chip, libraries] : code->items()) {
          if (libraries.is_array() && !libraries.empty()) {
            app.chips.push_back(chip);
          }
        }
      }
      apps.push_back(std::move(app));
    }
    std::ranges::sort(apps, [](const PhoneApp& a, const PhoneApp& b) {
      return std::ranges::lexicographical_compare(a.name, b.name, {}, ::tolower, ::tolower);
    });
    return apps;
  }

  bool runsHere(const PhoneApp& app, bool phoneOnlyPart) {
    const auto made = [&app](std::string_view chip) { return std::ranges::contains(app.chips, chip); };
    return app.chips.empty() || made("x86_64") || (phoneOnlyPart && made("arm64-v8a"));
  }

  std::string plainName(std::string_view name) {
    std::string plain;
    for (const char c : name) {
      const auto byte = static_cast<unsigned char>(c);
      if (std::isspace(byte) == 0) {
        plain.push_back(static_cast<char>(byte < 0x80 ? std::tolower(byte) : byte));
      }
    }
    return plain;
  }

  const PhoneApp* named(const std::vector<PhoneApp>& apps, std::string_view wanted) {
    const std::string plain = plainName(wanted);
    if (plain.size() < kLeastLetters) {
      return nullptr;
    }
    const PhoneApp* starts = nullptr;
    for (const PhoneApp& app : apps) {
      const std::string name = plainName(app.name);
      if (name == plain) {
        return &app;
      }
      if (starts == nullptr && name.starts_with(plain)) {
        starts = &app;
      }
    }
    return starts;
  }

} // namespace android

struct PhoneApps::Copy {
  std::string device;
  std::string package;
  fs::path folder;
  std::function<void(Failure)> done;
  struct File {
    std::string name;
    std::uint64_t size = 0;
  };
  std::vector<File> files;
  std::size_t at = 0;
  std::uint64_t offset = 0; // in the file at `at`
  bool stopped = false;
  Bringing shown;
};

PhoneApps::PhoneApps(SessionBus* bus, std::string folder, std::function<void()> changed)
    : m_folder(std::move(folder)), m_changed(std::move(changed)) {
  if (bus == nullptr) {
    return;
  }
  m_link = sdbus::createProxy(
      bus->connection(), sdbus::ServiceName{"org.andromeda.Link1"}, sdbus::ObjectPath{"/org/andromeda/Link1"}
  );
  m_link->uponSignal("SharingAnswered")
      .onInterface(kLinkInterface)
      .call([this](const std::string& device, const std::string& feature, bool allowed) {
        if (feature != kFeature || !m_phone || m_phone->id != device) {
          return;
        }
        if (allowed) {
          read();
        } else {
          m_phone->access = Access::Denied;
          m_changed();
        }
      });
}

PhoneApps::~PhoneApps() {
  for (const auto& [package, copy] : m_copies) {
    copy->stopped = true;
    removeFolder(copy->folder);
  }
}

void PhoneApps::setDevices(const std::vector<LinkDevice>& devices) {
  const auto found = std::ranges::find(devices, true, &LinkDevice::connected);
  if (m_link == nullptr || found == devices.end()) {
    if (m_phone) {
      m_phone.reset();
      ++m_ask;
      m_changed();
    }
    return;
  }
  if (!m_phone || m_phone->id != found->id) {
    m_phone = Phone{.id = found->id, .name = found->name, .access = Access::Loading, .apps = {}};
    read();
  }
}

void PhoneApps::read() {
  if (!m_phone) {
    return;
  }
  ++m_ask;
  if (m_phone->access != Access::Ready) {
    m_phone->access = Access::Loading;
  }
  m_changed();
  readIndex(0, {});
}

void PhoneApps::readFile(
    const std::string& device, const std::string& path, std::uint64_t offset, std::uint32_t length,
    std::function<void(std::optional<Access> refused, std::vector<std::uint8_t> data)> done
) {
  m_link->callMethodAsync("ReadFile")
      .onInterface(kLinkInterface)
      .withArguments(device, path, offset, length)
      .uponReplyInvoke([done = std::move(done)](std::optional<sdbus::Error> error, std::vector<std::uint8_t> data) {
        done(error.has_value() ? std::optional(refusal(*error)) : std::nullopt, std::move(data));
      });
}

void PhoneApps::readIndex(std::uint64_t offset, std::string text) {
  readFile(
      m_phone->id, kIndex, offset, kChunk,
      [this, ask = m_ask, text = std::move(text)](std::optional<Access> refused, std::vector<std::uint8_t> data) mutable {
        if (ask != m_ask || !m_phone) {
          return;
        }
        if (refused) {
          m_phone->access = *refused;
          m_changed();
          return;
        }
        text.append(data.begin(), data.end());
        if (data.size() == kChunk && text.size() < kMaxIndex) {
          readIndex(text.size(), std::move(text));
          return;
        }
        auto apps = android::parsePhoneApps(text);
        m_phone->access = apps ? Access::Ready : Access::Failed;
        m_phone->apps = std::move(apps).value_or(std::vector<android::PhoneApp>{});
        m_changed();
      }
  );
}

void PhoneApps::ask() {
  if (!m_phone) {
    return;
  }
  m_phone->access = Access::Asked;
  m_changed();
  m_link->callMethodAsync("AskSharing")
      .onInterface(kLinkInterface)
      .withArguments(m_phone->id, std::string(kFeature))
      .uponReplyInvoke([this, ask = m_ask](std::optional<sdbus::Error> error) {
        if (ask != m_ask || !m_phone || !error.has_value()) {
          return;
        }
        m_phone->access = refusal(*error) == Access::TooOld ? Access::TooOld : Access::Failed;
        m_changed();
      });
}

const PhoneApps::Bringing* PhoneApps::bringing(const std::string& package) const {
  const auto it = m_copies.find(package);
  return it == m_copies.end() ? nullptr : &it->second->shown;
}

void PhoneApps::stop(const std::string& package) {
  if (const auto it = m_copies.find(package); it != m_copies.end() && !it->second->shown.installing) {
    const auto copy = it->second;
    copy->done = nullptr;
    end(copy, Failure::None);
  }
}

void PhoneApps::end(const std::shared_ptr<Copy>& copy, Failure failure) {
  copy->stopped = true;
  removeFolder(copy->folder);
  m_copies.erase(copy->package);
  if (const auto done = std::exchange(copy->done, nullptr)) {
    done(failure);
  }
  m_changed();
}

void PhoneApps::bring(const std::string& package, std::function<void(Failure)> done) {
  if (!m_phone || m_copies.contains(package) || !android::validPackage(package)) {
    return;
  }
  auto copy = std::make_shared<Copy>();
  copy->device = m_phone->id;
  copy->package = package;
  copy->folder = fs::path(xdg::cacheHome()) / "andromeda" / m_folder / package;
  copy->done = std::move(done);
  m_copies[package] = copy;
  m_changed();
  using Entry = sdbus::Struct<std::string, bool, std::uint64_t, std::uint64_t>; // name, folder, size, changed
  m_link->callMethodAsync("ListFiles")
      .onInterface(kLinkInterface)
      .withArguments(copy->device, "/Apps/" + package)
      .uponReplyInvoke([this, copy](std::optional<sdbus::Error> error, std::vector<Entry> entries) {
        if (copy->stopped) {
          return;
        }
        if (error.has_value()) {
          (void)refusal(*error);
        }
        for (const Entry& entry : entries) {
          if (!entry.get<1>() && android::validApkName(entry.get<0>()) && entry.get<2>() > 0) {
            copy->files.push_back({.name = entry.get<0>(), .size = entry.get<2>()});
            copy->shown.total += entry.get<2>();
          }
        }
        if (error.has_value() || copy->files.empty() || copy->shown.total > kMaxApp) {
          end(copy, Failure::Copy);
          return;
        }
        BlockingPool::instance().run<Failure>(
            m_alive,
            [folder = copy->folder, needed = copy->shown.total] {
              std::error_code failed;
              fs::remove_all(folder, failed);
              fs::create_directories(folder, failed);
              if (failed) {
                kLog.warn("{}: {}", folder.string(), failed.message());
                return Failure::Copy;
              }
              // The copy, and the app unpacked from it.
              const auto space = fs::space(folder, failed);
              return !failed && space.available < needed * 3 ? Failure::Room : Failure::None;
            },
            [this, copy](Failure failure) {
              if (copy->stopped) {
                return;
              }
              if (failure != Failure::None) {
                end(copy, failure);
              } else {
                copyNext(copy);
              }
            }
        );
      });
}

void PhoneApps::copyNext(const std::shared_ptr<Copy>& copy) {
  const Copy::File& file = copy->files[copy->at];
  const auto length = static_cast<std::uint32_t>(std::min<std::uint64_t>(kChunk, file.size - copy->offset));
  readFile(
      copy->device, "/Apps/" + copy->package + "/" + file.name, copy->offset, length,
      [this, copy, length](std::optional<Access> refused, std::vector<std::uint8_t> data) {
        if (copy->stopped) {
          return;
        }
        // Shorter than its size: the app changed on the phone meanwhile.
        if (refused || data.size() != length) {
          end(copy, Failure::Copy);
          return;
        }
        // A part of the temporary copy, which goes away whole when anything stops it.
        const fs::path partPath = copy->folder / copy->files[copy->at].name;
        const bool first = copy->offset == 0;
        BlockingPool::instance().run<bool>(
            m_alive,
            [partPath, first, data = std::move(data)] {
              std::ofstream out(partPath, std::ios::binary | (first ? std::ios::trunc : std::ios::app));
              out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
              return bool(out.flush());
            },
            [this, copy, length](bool written) {
              if (copy->stopped) {
                return;
              }
              if (!written) {
                end(copy, Failure::Room);
                return;
              }
              const auto percent = [&shown = copy->shown] { return shown.bytes * 100 / shown.total; };
              const auto before = percent();
              copy->offset += length;
              copy->shown.bytes += length;
              if (copy->offset == copy->files[copy->at].size) {
                copy->offset = 0;
                ++copy->at;
              }
              if (copy->at == copy->files.size()) {
                install(copy);
                return;
              }
              if (percent() != before) {
                m_changed();
              }
              copyNext(copy);
            }
        );
      }
  );
}

void PhoneApps::install(const std::shared_ptr<Copy>& copy) {
  copy->shown.installing = true;
  m_changed();
  std::vector<std::string> args{"droiduin", "install"};
  for (const Copy::File& file : copy->files) {
    args.push_back((copy->folder / file.name).string());
  }
  BlockingPool::instance().run<bool>(
      m_alive,
      [args = std::move(args)] {
        const auto result = process::runSync(args);
        if (!result) {
          kLog.warn("install failed: {}", result.err);
        }
        return bool(result);
      },
      [this, copy](bool installed) { end(copy, installed ? Failure::None : Failure::Install); }
  );
}
