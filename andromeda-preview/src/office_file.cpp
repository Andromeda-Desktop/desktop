#include "office_file.h"

#include "core/log.h"
#include "file_kind.h"
#include "protocols/async_file_writer.h"
#include "protocols/uri.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fcntl.h>
#include <format>
#include <fstream>
#include <functional>
#include <gio/gio.h>
#include <glib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>
#include <vector>

namespace preview {

  namespace {
    namespace fs = std::filesystem;
    constexpr Logger kLog("office");
    constexpr const char* kPatience = "180"; // seconds
    constexpr std::size_t kKept = 40;        // files in the cache

    // Runs inside LibreOffice, in a profile of our own. Only what a file leaves open is changed: a page set up by hand
    // (a scale, a print area) stays as it is.
    constexpr const char* kModule = R"BASIC(Option Explicit

Sub Make(source As String, target As String)
  Dim how(4) As New com.sun.star.beans.PropertyValue
  Dim out(0) As New com.sun.star.beans.PropertyValue
  Dim doc As Object, kind As String
  how(0).Name = "Hidden" : how(0).Value = True
  how(1).Name = "ReadOnly" : how(1).Value = True
  how(2).Name = "MacroExecutionMode" : how(2).Value = 0
  how(3).Name = "UpdateDocMode" : how(3).Value = 0
  how(4).Name = "Silent" : how(4).Value = True
  ' A file without a password does not open with an empty one.
  If Environ("ANDROMEDA_OFFICE_PASSWORD") <> "" Then
    how(4).Name = "Password" : how(4).Value = Environ("ANDROMEDA_OFFICE_PASSWORD")
  End If
  On Error GoTo Finish
  doc = StarDesktop.loadComponentFromURL(source, "_blank", 0, how())
  kind = "writer"
  If doc.supportsService("com.sun.star.sheet.SpreadsheetDocument") Then
    kind = "calc"
    FitSheets(doc)
  ElseIf doc.supportsService("com.sun.star.presentation.PresentationDocument") Then
    kind = "impress"
  ElseIf doc.supportsService("com.sun.star.drawing.DrawingDocument") Then
    kind = "draw"
  End If
  out(0).Name = "FilterName" : out(0).Value = kind & "_pdf_Export"
  doc.storeToURL(target, out())
Finish:
  StarDesktop.terminate()
End Sub

' A table wider than its page goes on a page on its side, then smaller, but never below half its size: then the page grows.
Sub FitSheets(doc As Object)
  Dim i As Long, k As Long, wide As Double, room As Double
  Dim sheet As Object, used As Object, page As Object, area As Object
  For i = 0 To doc.Sheets.Count - 1
    sheet = doc.Sheets.getByIndex(i)
    page = doc.StyleFamilies.getByName("PageStyles").getByName(sheet.PageStyle)
    If page.PageScale = 100 And page.ScaleToPages = 0 And page.ScaleToPagesX = 0 And page.ScaleToPagesY = 0 And UBound(sheet.getPrintAreas()) < 0 Then
      used = sheet.createCursor()
      used.gotoStartOfUsedArea(False)
      used.gotoEndOfUsedArea(True)
      area = used.RangeAddress
      wide = 0
      For k = area.StartColumn To area.EndColumn
        If sheet.Columns.getByIndex(k).IsVisible Then wide = wide + sheet.Columns.getByIndex(k).Width
      Next k
      room = page.LeftMargin + page.RightMargin
      If wide > page.Width - room Then
        If page.Width < page.Height Then
          k = page.Width
          page.IsLandscape = True
          page.Width = page.Height
          page.Height = k
        End If
        If wide > page.Width - room Then
          If wide / 2 > page.Width - room Then
            page.Height = page.Height * (wide / 2 + room) / page.Width
            page.Width = wide / 2 + room
          End If
          page.ScaleToPagesX = 1
          page.ScaleToPagesY = 0
        End If
      End If
      Heads(sheet, area)
    End If
  Next i
End Sub

' The names over the columns come again on every page: a first row all of words, over one with a number.
Sub Heads(sheet As Object, area As Object)
  Dim k As Long, numbers As Boolean
  Dim row As New com.sun.star.table.CellRangeAddress
  If sheet.PrintTitleRows Or area.EndRow - area.StartRow < 2 Then Exit Sub
  For k = area.StartColumn To area.EndColumn
    If sheet.getCellByPosition(k, area.StartRow).Type <> com.sun.star.table.CellContentType.TEXT Then Exit Sub
    If sheet.getCellByPosition(k, area.StartRow + 1).Type = com.sun.star.table.CellContentType.VALUE Then numbers = True
  Next k
  If Not numbers Then Exit Sub
  row.Sheet = area.Sheet
  row.StartRow = area.StartRow
  row.EndRow = area.StartRow
  sheet.setTitleRows(row)
  sheet.setPrintTitleRows(True)
End Sub
)BASIC";

    // `password` goes in the program's surroundings, since every user can read its arguments. Flatpak needs the
    // user's own surroundings to start; anything else gets none of them.
    void run(const std::vector<std::string>& sandbox, std::initializer_list<std::string> command, const std::string& password) {
      std::vector<std::string> args{"timeout", kPatience};
      args.insert(args.end(), sandbox.begin(), sandbox.end());
      args.insert(args.end(), command);
      gchar** env = sandbox.front() == "flatpak" ? g_get_environ() : nullptr;
      if (env == nullptr) {
        env = g_environ_setenv(env, "PATH", "/usr/bin:/bin", TRUE);
        env = g_environ_setenv(env, "HOME", g_get_home_dir(), TRUE);
        for (const char* name : {"LANG", "LC_ALL", "XDG_CONFIG_HOME", "XDG_DATA_HOME"}) {
          if (const char* value = g_getenv(name); value != nullptr) {
            env = g_environ_setenv(env, name, value, TRUE);
          }
        }
      }
      env = g_environ_setenv(env, "ANDROMEDA_OFFICE_PASSWORD", password.c_str(), TRUE);
      std::vector<gchar*> argv;
      for (const std::string& arg : args) {
        argv.push_back(const_cast<gchar*>(arg.c_str()));
      }
      argv.push_back(nullptr);
      g_spawn_sync(nullptr, argv.data(), env,
                   static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL), nullptr, nullptr,
                   nullptr, nullptr, nullptr, nullptr);
      g_strfreev(env);
    }

    // LibreOffice makes its profile at the first start and overwrites what stands there, so the module goes in after it.
    void prepare(const std::vector<std::string>& sandbox, const std::string& profile, const fs::path& folder) {
      const fs::path basic = folder / "user" / "basic" / "Standard";
      std::error_code ec;
      if (!fs::exists(basic / "script.xlb", ec)) {
        run(sandbox, {profile, "--headless", "--norestore", "--terminate_after_init"}, {});
      }
      gchar* text = g_markup_escape_text(kModule, -1);
      const std::string module = std::format("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE script:module PUBLIC \"-//OpenOffice.org//DTD "
                                             "OfficeDocument 1.0//EN\" \"module.dtd\">\n<script:module xmlns:script=\"http://openoffice.org/2000/script\" "
                                             "script:name=\"Module1\" script:language=\"StarBasic\">{}</script:module>\n",
                                             text);
      g_free(text);
      andromeda::writeFileReplacing(basic / "Module1.xba", module, 0600, 0700);
    }

    // A Word, Excel or PowerPoint file with a password is another kind of file inside: a list of streams, one of which
    // holds the document.
    bool hasPassword(const fs::path& path) {
      std::ifstream in(path, std::ios::binary);
      std::string start(64 * 1024, '\0');
      in.read(start.data(), static_cast<std::streamsize>(start.size()));
      start.resize(static_cast<std::size_t>(in.gcount()));
      in.clear();
      in.seekg(0, std::ios::end);
      const auto size = static_cast<std::streamoff>(in.tellg());
      if (!start.starts_with("\xD0\xCF\x11\xE0")) {
        return false;
      }
      std::string name;
      for (const char c : std::string_view("EncryptedPackage")) {
        name += c;
        name += '\0';
      }
      if (start.contains(name)) {
        return true;
      }
      // The list may stand anywhere: its first sector is written in the head.
      if (start.size() < 0x34) {
        return false;
      }
      const auto byte = [&start](std::size_t at) { return static_cast<std::uint32_t>(static_cast<unsigned char>(start[at])); };
      const std::uint32_t first = byte(0x30) | byte(0x31) << 8 | byte(0x32) << 16 | byte(0x33) << 24;
      const std::uint32_t shift = byte(0x1E);
      if (shift != 9 && shift != 12) {
        return false;
      }
      const std::streamoff at = (static_cast<std::streamoff>(first) + 1) << shift;
      if (at >= size) {
        return false;
      }
      std::string list(4096, '\0');
      in.seekg(at);
      in.read(list.data(), static_cast<std::streamsize>(list.size()));
      return list.contains(name);
    }

    void keepNewest(const fs::path& dir) {
      std::vector<std::pair<fs::file_time_type, fs::path>> made;
      std::error_code ec;
      for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.path().extension() == ".pdf") {
          made.emplace_back(entry.last_write_time(ec), entry.path());
        }
      }
      if (made.size() > kKept) {
        std::ranges::sort(made, std::greater{});
        for (std::size_t i = kKept; i < made.size(); ++i) {
          fs::remove(made[i].second, ec);
        }
      }
    }
  } // namespace

  bool isOfficeFile(const fs::path& path) {
    GFile* file = g_file_new_for_path(path.c_str());
    GFileInfo* info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE, G_FILE_QUERY_INFO_NONE, nullptr, nullptr);
    const char* type = info != nullptr ? g_file_info_get_content_type(info) : nullptr;
    const bool office = type != nullptr && kindForContentType(type) == FileKind::Office;
    g_clear_object(&info);
    g_object_unref(file);
    return office;
  }

  std::string officeProgram() {
    // Flathub's comes with a start script of its app's name.
    for (const char* name : {"soffice", "libreoffice", "org.libreoffice.LibreOffice"}) {
      if (gchar* found = g_find_program_in_path(name); found != nullptr) {
        std::string path = found;
        g_free(found);
        return path;
      }
    }
    for (const fs::path& where : {fs::path("/var/lib/flatpak"), fs::path(g_get_user_data_dir()) / "flatpak"}) {
      const fs::path script = where / "exports" / "bin" / "org.libreoffice.LibreOffice";
      if (access(script.c_str(), X_OK) == 0) {
        return script.string();
      }
    }
    return {};
  }

  std::string officeMacroUrl(const fs::path& source, const fs::path& target) {
    // LibreOffice undoes one layer of escapes before it reads the words between the quotes, so there are two.
    const auto address = [](const fs::path& path) {
      std::string out;
      for (const char c : uri::fileUri(path.string())) {
        out += c == '%' ? "%25" : std::string(1, c);
      }
      return out;
    };
    return std::format("macro:///Standard.Module1.Make(\"{}\",\"{}\")", address(source), address(target));
  }

  std::vector<std::string> officeSandbox(const std::string& program, const fs::path& source, const fs::path& profile, const fs::path& work) {
    std::error_code ec;
    const std::string real = fs::canonical(program, ec).string();
    if (fs::path(program).filename() == "org.libreoffice.LibreOffice") { // Flathub's: Flatpak has the sandbox
      // A colon in a name would end the path.
      const auto access = [](const fs::path& path) {
        std::string out = "--filesystem=";
        for (const char c : path.string()) {
          out += c == ':' || c == '\\' ? std::string{'\\', c} : std::string(1, c);
        }
        return out;
      };
      std::vector<std::string> args{"flatpak", "run", "--sandbox", access(profile), access(work)};
      if (!source.empty()) {
        args.push_back(access(source) + ":ro");
      }
      args.emplace_back("org.libreoffice.LibreOffice");
      return args;
    }
    std::vector<std::string> args{"bwrap", "--unshare-all", "--die-with-parent", "--new-session"};
    const auto add = [&args](std::initializer_list<std::string> more) { args.insert(args.end(), more); };
    add({"--ro-bind", "/usr", "/usr"});
    for (const char* dir : {"bin", "sbin", "lib", "lib64"}) {
      add({"--symlink", std::string("usr/") + dir, std::string("/") + dir});
    }
    for (const char* dir : {"/etc/fonts", "/etc/ld.so.cache", "/etc/alternatives", "/etc/libreoffice",
                            "/var/cache/fontconfig", "/opt"}) {
      add({"--ro-bind-try", dir, dir});
    }
    add({"--proc", "/proc", "--dev", "/dev", "--tmpfs", "/tmp"});
    for (const fs::path& fonts : {fs::path(g_get_home_dir()) / ".fonts", fs::path(g_get_user_data_dir()) / "fonts",
                                  fs::path(g_get_user_config_dir()) / "fontconfig"}) {
      add({"--ro-bind-try", fonts.string(), fonts.string()});
    }
    if (!real.starts_with("/usr/") && !real.starts_with("/opt/")) { // one the user unpacked somewhere: <folder>/program/soffice
      const fs::path folder = fs::path(real).parent_path();
      const std::string whole = (folder.filename() == "program" && folder.parent_path() != g_get_home_dir() ? folder.parent_path() : folder).string();
      add({"--ro-bind-try", whole, whole});
    }
    if (!source.empty()) {
      add({"--ro-bind", source.string(), source.string()});
    }
    add({"--bind", profile.string(), profile.string(), "--bind", work.string(), work.string(), "--", real});
    return args;
  }

  OfficePdf officePdf(const fs::path& source, const std::string& password) {
    const std::string program = officeProgram();
    if (program.empty()) {
      return {.path = {}, .missing = true};
    }
    struct stat st{};
    if (stat(source.c_str(), &st) != 0) {
      return {};
    }
    const bool locked = hasPassword(source);
    if (locked && password.empty()) {
      return {.path = {}, .locked = true};
    }
    const fs::path dir = fs::path(g_get_user_cache_dir()) / "andromeda" / "preview-office";
    // The number changes when the pages come out another way than before.
    const std::string key = std::format("{:016x}", std::hash<std::string>{}(
                                                       std::format("2\n{}\n{}\n{}.{}", source.string(), st.st_size, st.st_mtim.tv_sec, st.st_mtim.tv_nsec)));
    const fs::path pdf = dir / (key + ".pdf");
    std::error_code ec;
    fs::create_directories(dir, ec);
    fs::permissions(dir, fs::perms::owner_all, ec);
    // Quick Look and the Viewer share the profile, which takes one LibreOffice at a time.
    const int lock = open((dir / "lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock >= 0) {
      flock(lock, LOCK_EX);
    }
    if (!fs::exists(pdf, ec)) {
      const auto start = std::chrono::steady_clock::now();
      const fs::path work = dir / (key + ".d");
      fs::remove_all(work, ec);
      fs::create_directories(work, ec);
      // A running LibreOffice with the user's own profile would take the job and never write the file.
      const std::string profile = "-env:UserInstallation=" + uri::fileUri((dir / "profile").string());
      fs::create_directories(dir / "profile", ec);
      prepare(officeSandbox(program, {}, dir / "profile", work), profile, dir / "profile");
      const auto sandbox = officeSandbox(program, source, dir / "profile", work);
      const fs::path made = work / "made.pdf";
      run(sandbox, {profile, "--headless", "--norestore", officeMacroUrl(source, made)}, password);
      const bool plain = !fs::exists(made, ec) && !locked;
      if (plain) { // where modules may not run
        run(sandbox, {profile, "--headless", "--norestore", "--convert-to", "pdf", "--outdir", work.string(), source.string()}, {});
        fs::rename(work / source.filename().replace_extension(".pdf"), made, ec);
      }
      fs::rename(made, pdf, ec);
      const bool ok = !ec;
      fs::remove_all(work, ec);
      kLog.info("{} converted {} in {} ms", Private{source.filename().string()}, !ok ? "failed" : plain ? "ok, with its pages as they are" : "ok",
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
      keepNewest(dir);
    }
    if (lock >= 0) {
      close(lock);
    }
    const bool made = fs::exists(pdf, ec);
    return {.path = made ? pdf : fs::path{}, .locked = locked && !made};
  }

} // namespace preview
