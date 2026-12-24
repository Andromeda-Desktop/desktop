#pragma once

#include <memory>
#include <sdbus-c++/sdbus-c++.h>

class AlarmService;
class SessionBus;

// org.andromeda.Alarms1 at /org/andromeda/Alarms1 on the shell's name: the user's alarms, for the Time app. List()
// gives them as JSON (AlarmService::json()); Set(json) adds one, or with "id" changes the fields it names, and gives
// the id; Remove(id), Stop(id), Snooze(id); Play(sound) plays a sound once. Changed() after every change.
class AlarmBusService {
public:
  AlarmBusService(SessionBus& bus, AlarmService& alarms);
  AlarmBusService(const AlarmBusService&) = delete;
  AlarmBusService& operator=(const AlarmBusService&) = delete;

private:
  std::unique_ptr<sdbus::IObject> m_object;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
