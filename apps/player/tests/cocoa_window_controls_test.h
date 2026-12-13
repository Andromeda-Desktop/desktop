#pragma once

class AppWindow;
class Display;
class Toplevel;

int runHeaderTest(const char* statePath);
float prepareHeader(AppWindow& app, float scale);
int exerciseControls(Display& display, Toplevel& surface, AppWindow& app);
void clickClose(Toplevel& surface);
