#pragma once

class Flex;
class LinkService;

namespace settings {

  // The phones Link knows, with their charge and how they are reached. They are paired and set up in the Link app,
  // which the button beside each opens. `link` may be null.
  void addSettingsDevices(Flex& content, const LinkService* link, float scale);

} // namespace settings
