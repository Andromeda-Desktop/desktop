#include "shell/network/qr_scan.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdint>
#include <string>

namespace {

  using qr_scan::FrameReader;
  using qr_scan::Payload;
  using qr_scan::Result;
  using qr_scan::Security;

  std::string packet(std::uint32_t width, std::uint32_t height, std::string gray) {
    std::string out;
    for (const std::uint32_t value : {width, height}) {
      for (int shift = 0; shift < 32; shift += 8) {
        out.push_back(static_cast<char>((value >> shift) & 0xFFU));
      }
    }
    return out + gray;
  }

  std::string header(std::uint32_t width, std::uint32_t height) { return packet(width, height, {}); }

  process::RunResult cameraRun(int exitCode, std::string line) {
    process::RunResult run;
    run.exitCode = exitCode;
    run.extraOutputs.emplace_back(3, std::move(line));
    return run;
  }

  process::RunResult imageRun(int exitCode, std::string out) {
    process::RunResult run;
    run.exitCode = exitCode;
    run.out = std::move(out);
    return run;
  }

} // namespace

TEST_MAIN(qr_scan) {
  {
    const auto payload = qr_scan::parsePayload(
        R"({"kind":"wifi","ssid":"CafeNet","security":"wpa","password":"hunter2hunter","hidden":false})"
    );
    TEST_CHECK(payload.has_value());
    TEST_CHECK(payload->kind == Payload::Kind::Wifi);
    TEST_CHECK(payload->ssid == "CafeNet");
    TEST_CHECK(payload->security == Security::Wpa);
    TEST_CHECK(payload->password == "hunter2hunter");
    TEST_CHECK(!payload->hidden);
    TEST_CHECK(!payload->eap.has_value());
  }
  {
    const auto payload =
        qr_scan::parsePayload(R"({"kind":"wifi","ssid":"Guest","security":"nopass","password":null,"hidden":false})");
    TEST_CHECK(payload.has_value());
    TEST_CHECK(payload->security == Security::Nopass);
    TEST_CHECK(!payload->password.has_value());
  }
  {
    const auto payload =
        qr_scan::parsePayload(R"({"kind":"wifi","ssid":"Back Room","security":"sae","password":"pw","hidden":true})");
    TEST_CHECK(payload.has_value());
    TEST_CHECK(payload->security == Security::Sae);
    TEST_CHECK(payload->hidden);
    const auto wep =
        qr_scan::parsePayload(R"({"kind":"wifi","ssid":"Old","security":"wep","password":"abcde","hidden":false})");
    TEST_CHECK(wep.has_value() && wep->security == Security::Wep);
  }
  {
    const auto payload = qr_scan::parsePayload(
        R"({"kind":"wifi","ssid":"Campus","security":"eap","password":null,"hidden":false,)"
        R"("eap":{"method":"PEAP","anonymous_identity":"anon@campus.edu","identity":"asha@campus.edu"}})"
    );
    TEST_CHECK(payload.has_value());
    TEST_CHECK(payload->security == Security::Eap);
    TEST_CHECK(payload->eap.has_value());
    TEST_CHECK(payload->eap->method == "PEAP");
    TEST_CHECK(payload->eap->anonymousIdentity == "anon@campus.edu");
    TEST_CHECK(payload->eap->identity == "asha@campus.edu");
    const auto bare = qr_scan::parsePayload(
        R"({"kind":"wifi","ssid":"Campus","security":"eap","password":null,"hidden":false,"eap":{"method":"TTLS"}})"
    );
    TEST_CHECK(bare.has_value() && bare->eap.has_value());
    TEST_CHECK(bare->eap->method == "TTLS" && bare->eap->identity.empty() && bare->eap->anonymousIdentity.empty());
  }
  {
    const auto payload = qr_scan::parsePayload(R"({"kind":"text","text":"https://example.org"})");
    TEST_CHECK(payload.has_value());
    TEST_CHECK(payload->kind == Payload::Kind::Text);
    TEST_CHECK(payload->text == "https://example.org");
  }
  {
    TEST_CHECK(!qr_scan::parsePayload("").has_value());
    TEST_CHECK(!qr_scan::parsePayload("not json").has_value());
    TEST_CHECK(!qr_scan::parsePayload("[1,2]").has_value());
    TEST_CHECK(!qr_scan::parsePayload(R"({"error":"not-found"})").has_value());
    TEST_CHECK(!qr_scan::parsePayload(R"({"kind":"contact"})").has_value());
    TEST_CHECK(!qr_scan::parsePayload(R"({"kind":"wifi","ssid":"","security":"wpa"})").has_value());
    TEST_CHECK(!qr_scan::parsePayload(R"({"kind":"wifi","ssid":"X","security":"wpa3-enterprise"})").has_value());
    TEST_CHECK(!qr_scan::parsePayload(R"({"kind":"wifi","ssid":"X"})").has_value());
  }
  {
    Payload payload;
    payload.ssid = "CafeNet";
    payload.password = "secret";
    payload.eap = qr_scan::EapInfo{.method = "PEAP", .anonymousIdentity = "a", .identity = "i"};
    payload.wipe();
    TEST_CHECK(payload.ssid.empty());
    TEST_CHECK(!payload.password.has_value());
    TEST_CHECK(!payload.eap.has_value());
  }
  {
    process::RunResult run =
        cameraRun(0, R"({"kind":"wifi","ssid":"CafeNet","security":"wpa","password":"pw","hidden":false})");
    run.out = "preview bytes that must not matter";
    const Result result = qr_scan::resultFromCameraRun(run, false);
    TEST_CHECK(result.kind == Result::Kind::Found);
    TEST_CHECK(result.payload.ssid == "CafeNet");
    TEST_CHECK(run.extraOutputs[0].second.empty());
    TEST_CHECK(run.out.empty());
  }
  {
    process::RunResult run = cameraRun(0, R"({"error":"no-camera"})");
    TEST_CHECK(qr_scan::resultFromCameraRun(run, false).kind == Result::Kind::NoCamera);
    process::RunResult busy = cameraRun(0, R"({"error":"capture-failed"})");
    const Result failed = qr_scan::resultFromCameraRun(busy, false);
    TEST_CHECK(failed.kind == Result::Kind::Failed && failed.error == "capture-failed");
    process::RunResult killed = cameraRun(143, "");
    const Result silent = qr_scan::resultFromCameraRun(killed, false);
    TEST_CHECK(silent.kind == Result::Kind::Failed && silent.error == "no-result");
    process::RunResult noLine;
    noLine.exitCode = 1;
    TEST_CHECK(qr_scan::resultFromCameraRun(noLine, false).kind == Result::Kind::Failed);
    process::RunResult garbage = cameraRun(0, "garbage");
    TEST_CHECK(qr_scan::resultFromCameraRun(garbage, false).kind == Result::Kind::Failed);
    process::RunResult wrongFd;
    wrongFd.extraOutputs.emplace_back(4, R"({"error":"no-camera"})");
    TEST_CHECK(qr_scan::resultFromCameraRun(wrongFd, false).kind == Result::Kind::Failed);
    process::RunResult stopped = cameraRun(143, "");
    const Result bad = qr_scan::resultFromCameraRun(stopped, true);
    TEST_CHECK(bad.kind == Result::Kind::Failed && bad.error == "invalid-preview");
  }
  {
    process::RunResult ok = imageRun(0, R"({"kind":"text","text":"hello"})");
    const Result found = qr_scan::resultFromImageRun(ok);
    TEST_CHECK(found.kind == Result::Kind::Found && found.payload.kind == Payload::Kind::Text);
    TEST_CHECK(ok.out.empty());
    process::RunResult none = imageRun(2, R"({"error":"not-found"})");
    TEST_CHECK(qr_scan::resultFromImageRun(none).kind == Result::Kind::NotFound);
    process::RunResult big = imageRun(1, R"({"error":"too-large"})");
    const Result tooLarge = qr_scan::resultFromImageRun(big);
    TEST_CHECK(tooLarge.kind == Result::Kind::Failed && tooLarge.error == "too-large");
    process::RunResult odd = imageRun(1, "");
    TEST_CHECK(qr_scan::resultFromImageRun(odd).kind == Result::Kind::Failed);
    process::RunResult slow = imageRun(143, "");
    slow.timedOut = true;
    const Result timeout = qr_scan::resultFromImageRun(slow);
    TEST_CHECK(timeout.kind == Result::Kind::Failed && timeout.error == "timeout");
    process::RunResult empty = imageRun(0, "garbage");
    TEST_CHECK(qr_scan::resultFromImageRun(empty).kind == Result::Kind::Failed);
  }
  {
    FrameReader reader;
    TEST_CHECK(reader.feed(packet(2, 2, std::string("\x00\x40\x80\xFF", 4))) == FrameReader::Status::Ok);
    const auto frame = reader.take();
    TEST_CHECK(frame.has_value());
    TEST_CHECK(frame->width == 2 && frame->height == 2);
    TEST_CHECK(frame->rgba.size() == 16);
    TEST_CHECK(frame->rgba[0] == 0 && frame->rgba[1] == 0 && frame->rgba[2] == 0 && frame->rgba[3] == 255);
    TEST_CHECK(frame->rgba[4] == 0x40 && frame->rgba[5] == 0x40 && frame->rgba[6] == 0x40 && frame->rgba[7] == 255);
    TEST_CHECK(frame->rgba[12] == 0xFF && frame->rgba[15] == 255);
    TEST_CHECK(!reader.take().has_value());
    TEST_CHECK(!reader.hasFrame());
  }
  {
    const std::string stream = packet(3, 2, std::string("\x01\x02\x03\x04\x05\x06", 6));
    for (std::size_t split = 1; split < stream.size(); ++split) {
      FrameReader reader;
      TEST_CHECK(reader.feed(std::string_view(stream).substr(0, split)) == FrameReader::Status::Ok);
      TEST_CHECK(reader.feed(std::string_view(stream).substr(split)) == FrameReader::Status::Ok);
      const auto frame = reader.take();
      TEST_CHECK(frame.has_value() && frame->width == 3 && frame->height == 2);
      TEST_CHECK(frame->rgba[20] == 0x06 && frame->rgba[0] == 0x01);
    }
    FrameReader bytewise;
    for (const char byte : stream) {
      TEST_CHECK(bytewise.feed(std::string_view(&byte, 1)) == FrameReader::Status::Ok);
    }
    TEST_CHECK(bytewise.take().has_value());
  }
  {
    FrameReader reader;
    const std::string stream = packet(1, 1, std::string("\x10", 1)) + packet(2, 1, std::string("\x20\x30", 2));
    TEST_CHECK(reader.feed(stream) == FrameReader::Status::Ok);
    const auto newest = reader.take();
    TEST_CHECK(newest.has_value() && newest->width == 2 && newest->rgba[0] == 0x20);
    TEST_CHECK(!reader.take().has_value());
    TEST_CHECK(reader.feed(packet(1, 1, std::string("\x55", 1))) == FrameReader::Status::Ok);
    const auto next = reader.take();
    TEST_CHECK(next.has_value() && next->width == 1 && next->rgba[0] == 0x55);
    const std::string unfinished = packet(2, 2, std::string("\x01\x02", 2));
    TEST_CHECK(reader.feed(unfinished) == FrameReader::Status::Ok);
    TEST_CHECK(!reader.hasFrame() && !reader.take().has_value());
  }
  {
    TEST_CHECK(FrameReader().feed(header(0, 10)) == FrameReader::Status::Invalid);
    TEST_CHECK(FrameReader().feed(header(10, 0)) == FrameReader::Status::Invalid);
    TEST_CHECK(FrameReader().feed(header(4097, 1)) == FrameReader::Status::Invalid);
    TEST_CHECK(FrameReader().feed(header(1, 4097)) == FrameReader::Status::Invalid);
    TEST_CHECK(FrameReader().feed(header(0xFFFFFFFFU, 0xFFFFFFFFU)) == FrameReader::Status::Invalid);
    TEST_CHECK(FrameReader().feed(header(4096, 4096)) == FrameReader::Status::Invalid);
    TEST_CHECK(FrameReader().feed(header(2048, 2048)) == FrameReader::Status::Invalid);
    FrameReader fine;
    TEST_CHECK(fine.feed(header(2048, 2047)) == FrameReader::Status::Ok);
    FrameReader sticky;
    TEST_CHECK(sticky.feed(header(0, 0)) == FrameReader::Status::Invalid);
    TEST_CHECK(sticky.feed(packet(1, 1, std::string("\x01", 1))) == FrameReader::Status::Invalid);
    TEST_CHECK(!sticky.take().has_value());
  }
  return 0;
}
