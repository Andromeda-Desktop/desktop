#pragma once

#include "helper_client.h"
#include "seal_keys.h"
#include "seals.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class AppWindow;
class Button;
class Node;
namespace desk {
  class FileChooser;
}

namespace viewer {

  // The steps that seal a document with a certificate: which one, its password, where the sealed copy goes. They show in
  // the popover of the signatures, whose window gives `size` and `build` to it. The document that is open stays as it is.
  class SealView {
  public:
    struct Host {
      AppWindow* window = nullptr;
      std::function<preview::HelperClient*()> helper;
      std::function<desk::FileChooser*()> chooser;
      std::filesystem::path path;
      std::function<SealLook()> look; // where on the pages it shows, and the picture of a signature
      std::function<void()> changed;  // other content, or another size; the popover opens again when it is closed
      std::function<void()> close;    // for the system's file dialog
      std::function<void()> back;     // to the signatures
      std::function<void(std::string text, std::string action, std::function<void()> run)> toast;
      std::function<void(const std::filesystem::path&)> open; // in a tab beside this one
      std::function<void()> saved;                            // a copy has all that is in the document
    };

    explicit SealView(Host host);
    ~SealView();
    SealView(const SealView&) = delete;
    SealView& operator=(const SealView&) = delete;

    // Logical px, before the ui scale.
    [[nodiscard]] std::pair<float, float> size() const;
    [[nodiscard]] std::unique_ptr<Node> build(float s);
    // It works on something, or waits for the file dialog: it goes on without its popover.
    [[nodiscard]] bool busy() const noexcept { return m_busy; }

  private:
    enum class Page : std::uint8_t {
      Loading,
      Start,  // none yet, or another one: make it or bring it
      Make,
      Open,   // the password of a file
      Choose,
    };

    void load(std::string wanted = {}); // `wanted`: the certificate picked out then
    void to(Page page);
    void make();
    void bring();                  // asks for the file
    void add(bool asked);          // without a password first
    void drop(const keys::Key& key);
    void seal();
    void where();                  // the password was right
    void write(const std::filesystem::path& target);
    void wrong(keys::Fault fault);
    void forget();
    [[nodiscard]] const keys::Key* chosen() const;

    Host m_host;
    Page m_page = Page::Loading;
    std::vector<keys::Key> m_keys;
    std::string m_chosen;
    std::string m_name;
    std::string m_password;
    std::filesystem::path m_file;
    std::string m_fault; // what went wrong, in words
    bool m_busy = false;
    Button* m_go = nullptr; // of the content that shows
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

  // "26 December 2026, 14:05", in this computer's own way.
  [[nodiscard]] std::string sealTime(std::int64_t seconds, bool shortly);

} // namespace viewer
