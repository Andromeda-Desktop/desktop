#include "app/service_host.h"

#include <algorithm>

ServiceHost::~ServiceHost() {
  stop();
  // A module that never started may hold what an earlier one owns.
  while (!m_modules.empty()) {
    m_modules.pop_back();
  }
}

void ServiceHost::add(std::unique_ptr<ServiceModule> module) { m_modules.push_back(std::move(module)); }

void ServiceHost::addWaiting(std::unique_ptr<ServiceModule> module) {
  m_waiting.push_back(module.get());
  add(std::move(module));
}

bool ServiceHost::waiting(const ServiceModule& module) const {
  return std::ranges::find(m_waiting, &module) != m_waiting.end();
}

bool ServiceHost::computeOrder() {
  m_order.resize(m_started);
  const auto placed = [this](std::string_view name) {
    return std::ranges::any_of(m_order, [name](const ServiceModule* module) { return module->name() == name; });
  };
  for (const auto& module : m_modules) {
    if (waiting(*module)) {
      continue;
    }
    for (std::string_view need : module->needs()) {
      const auto needed =
          std::ranges::find_if(m_modules, [need](const auto& other) { return other->name() == need; });
      if (needed == m_modules.end()) {
        m_error = std::string(module->name()) + " needs missing module " + std::string(need);
        return false;
      }
      if (waiting(**needed)) {
        m_error = std::string(module->name()) + " needs module " + std::string(need) + ", which has not started";
        return false;
      }
    }
  }
  const auto unplaced = [&](const auto& module) { return !waiting(*module) && !placed(module->name()); };
  // The first module in registration order whose needs are all placed goes next.
  while (m_order.size() + m_waiting.size() < m_modules.size()) {
    const auto next = std::ranges::find_if(m_modules, [&](const auto& module) {
      return unplaced(module) && std::ranges::all_of(module->needs(), placed);
    });
    if (next == m_modules.end()) {
      const auto stuck = std::ranges::find_if(m_modules, unplaced);
      m_error = std::string((*stuck)->name()) + " is in or needs a dependency cycle";
      m_order.resize(m_started);
      return false;
    }
    m_order.push_back(next->get());
  }
  return true;
}

bool ServiceHost::start(const Config& config) {
  m_error.clear();
  if (!computeOrder()) {
    return false;
  }
  while (m_started < m_order.size()) {
    m_order[m_started++]->start(config);
  }
  return true;
}

bool ServiceHost::start(const Config& config, const ServiceModule& module) {
  if (std::erase(m_waiting, &module) == 0) {
    return start(config);
  }
  if (start(config)) {
    return true;
  }
  m_waiting.push_back(&module);
  return false;
}

void ServiceHost::stop() {
  while (m_started > 0) {
    m_order[--m_started]->stop();
  }
}

void ServiceHost::reload(const Config& config, const ConfigChangeSet& change) {
  for (std::size_t i = 0; i < m_started; ++i) {
    if (m_order[i]->reads(change)) {
      m_order[i]->reload(config);
    }
  }
}

bool ServiceHost::reads(const ConfigChangeSet& change) const {
  for (std::size_t i = 0; i < m_started; ++i) {
    if (m_order[i]->reads(change)) {
      return true;
    }
  }
  return false;
}
