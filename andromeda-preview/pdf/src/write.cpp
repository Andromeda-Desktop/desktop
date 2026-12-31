// Writes a document with libqpdf's C++ writer: its C interface cannot carry a lock over from another file.

#include <qpdf/Buffer.hh>
#include <qpdf/Pl_Flate.hh>
#include <qpdf/Pl_RunLength.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFWriter.hh>
#include <qpdf/qpdf-c.h>

#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

namespace {
  char* copyOf(const std::string& text) {
    char* out = static_cast<char*>(std::malloc(text.size() + 1));
    if (out != nullptr) {
      std::memcpy(out, text.c_str(), text.size() + 1);
    }
    return out;
  }
} // namespace

// The most one stream may unpack to, for every document of this process; past it, reading that stream fails.
extern "C" void andromeda_pdf_limit(unsigned long long bytes) {
  Pl_Flate::memory_limit(bytes);
  Pl_RunLength::setMemoryLimit(bytes);
}

// `locked`: a file whose lock the new one gets, or null. `password`: an AES-256 lock of its own, or null.
// Returns malloc memory in `out` and its length, or null and malloc text in `error`.
extern "C" void andromeda_pdf_write(qpdf_data document, qpdf_data locked, const char* password, int pack, int repack,
                                    unsigned char** out, std::size_t* length, char** error) {
  *out = nullptr;
  *length = 0;
  *error = nullptr;
  try {
    QPDFWriter writer(*qpdf_c_get_qpdf(document));
    writer.setOutputMemory();
    writer.setObjectStreamMode(pack != 0 ? qpdf_o_generate : qpdf_o_preserve);
    // Pictures are never touched here; general codings are redone only when a smaller file is the point.
    writer.setCompressStreams(true);
    writer.setDecodeLevel(repack != 0 ? qpdf_dl_generalized : qpdf_dl_none);
    writer.setRecompressFlate(repack != 0);
    writer.setPreserveEncryption(false);
    if (password != nullptr) {
      writer.setR6EncryptionParameters(password, password, true, true, true, true, true, true, qpdf_r3p_full, true);
    } else if (locked != nullptr) {
      writer.copyEncryptionParameters(*qpdf_c_get_qpdf(locked));
    }
    writer.write();
    const auto buffer = writer.getBufferSharedPointer();
    if (!buffer || buffer->getSize() == 0) {
      *error = copyOf("nothing was written");
      return;
    }
    *out = static_cast<unsigned char*>(std::malloc(buffer->getSize()));
    if (*out == nullptr) {
      *error = copyOf("out of memory");
      return;
    }
    std::memcpy(*out, buffer->getBuffer(), buffer->getSize());
    *length = buffer->getSize();
  } catch (const std::exception& e) {
    *error = copyOf(e.what());
  } catch (...) {
    *error = copyOf("unknown");
  }
}
