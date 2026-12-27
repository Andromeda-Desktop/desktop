#pragma once

#include "dbus/name_owner_watch.h"
#include "dbus/picture_text/picture_text_client.h"

#include <map>
#include <memory>

namespace sdbus {
  class IConnection;
  class IProxy;
} // namespace sdbus

namespace picture_text {

  // Client over the session bus. Nothing is on the bus until the first call, and again once no read, call or model
  // listener needs it.
  class DbusClient final : public Client {
  public:
    explicit DbusClient(sdbus::IConnection& sessionBus);
    ~DbusClient() override;
    DbusClient(const DbusClient&) = delete;
    DbusClient& operator=(const DbusClient&) = delete;

    ReadId read(const Picture& picture, const std::vector<std::string>& scripts, Reading reading) override;
    void focus(ReadId id, const Area& area) override;
    void stop(ReadId id) override;
    void finish(ReadId id) override;
    void models(Models done) override;
    void download(const std::string& name, std::function<void(std::optional<Error>)> done) override;
    void remove(const std::string& name, std::function<void(std::optional<Error>)> done) override;
    void setModelListener(ModelChanged listener) override;

  private:
    struct Read {
      std::optional<std::uint32_t> service; // empty until the reply to Read
      std::optional<Area> focus;            // asked before that reply
      bool finish = false;                  // the same
      Reading reading;
      std::vector<Line> lines;
    };
    // A signal that came before the reply naming its read.
    struct Early {
      std::uint32_t service = 0;
      std::function<void(ReadId)> deliver;
    };

    bool connect();
    // Drops the proxy and the name watch from the next loop turn when nothing needs them.
    void releaseWhenIdle();
    void replied(ReadId id, std::expected<std::uint32_t, End> result);
    void route(std::uint32_t service, std::function<void(ReadId)> deliver);
    void found(ReadId id, std::vector<Line> lines);
    void fill(ReadId id, std::vector<Line> lines);
    void changed(const Read& read);
    void end(ReadId id, End how, const std::vector<std::string>& missing);
    void endAll();
    void sendFocus(std::uint32_t service, const Area& area);
    void sendStop(std::uint32_t service);
    void callModel(const char* method, const std::string& name, std::function<void(std::optional<Error>)> done);

    sdbus::IConnection& m_bus;
    std::unique_ptr<sdbus::IProxy> m_proxy;
    NameOwnerWatch m_owner;
    std::map<ReadId, Read> m_reads;
    std::vector<Early> m_early;
    ModelChanged m_modelChanged;
    ReadId m_last = 0;
    int m_starting = 0;
    int m_calls = 0;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace picture_text
