#pragma once

class CalendarService;
class IpcService;

// `andromeda-shell msg calendar-*`: the events, and adding, changing and removing them, as JSON.
void registerCalendarIpc(IpcService& ipc, CalendarService& calendars);
