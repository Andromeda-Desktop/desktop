#pragma once

#include "picture_text/picture_text_client.h"

// Stands where the D-Bus client of org.andromeda.PictureText1 goes (libdesk-system/src/dbus/picture_text): every call
// answers that the service is not there.
class UnavailablePictureTextClient final : public PictureTextClient {
public:
  void models(Models done) override { done(std::unexpected(Error::Unavailable)); }
  void download(const std::string& /*name*/, std::function<void(std::optional<Error>)> done) override {
    done(Error::Unavailable);
  }
  void remove(const std::string& /*name*/, std::function<void(std::optional<Error>)> done) override {
    done(Error::Unavailable);
  }
  void setModelListener(ModelChanged /*listener*/) override {}
};
