#pragma once

#include <cstddef>
#include <memory>

namespace andromeda {

  // The part Server owns, seen through the interface `Part`. It reads Server's own pointer at each use, so it is null
  // before the part exists and after teardown dropped it.
  template <class Part> class PartRef {
  public:
    template <class Owned>
    PartRef(const std::unique_ptr<Owned>& owner)
        : m_owner(&owner), m_read([](const void* pointer) -> Part* {
            return static_cast<const std::unique_ptr<Owned>*>(pointer)->get();
          }) {}

    [[nodiscard]] Part* get() const { return m_read(m_owner); }
    [[nodiscard]] Part* operator->() const { return get(); }
    [[nodiscard]] Part& operator*() const { return *get(); }
    [[nodiscard]] explicit operator bool() const { return get() != nullptr; }
    [[nodiscard]] bool operator==(std::nullptr_t) const { return get() == nullptr; }

  private:
    const void* m_owner;
    Part* (*m_read)(const void*);
  };

} // namespace andromeda
