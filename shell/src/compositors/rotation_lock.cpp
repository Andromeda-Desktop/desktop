#include "compositors/rotation_lock.h"

std::string RotationLock::connector() const {
  if (!m_outputs.connectorWith || !m_outputs.property) {
    return {};
  }
  std::string name = m_outputs.connectorWith("rotation");
  if (!name.empty() && m_outputs.property(name, "auto_rotate") == "never") {
    name.clear();
  }
  return name;
}

bool RotationLock::locked() const {
  const std::string name = connector();
  return !name.empty() && !m_outputs.property(name, "rotation_lock").empty();
}

void RotationLock::toggle() {
  if (const std::string name = connector(); !name.empty() && m_outputs.setProperty) {
    m_outputs.setProperty(name, "rotation_lock", locked() ? "" : "current");
  }
}

bool RotationLock::refresh() {
  const bool wasAvailable = m_available;
  const bool wasLocked = m_locked;
  m_available = available();
  m_locked = locked();
  if (wasAvailable && m_available && wasLocked != m_locked && m_onChange) {
    m_onChange(m_locked);
  }
  return wasAvailable != m_available || wasLocked != m_locked;
}
