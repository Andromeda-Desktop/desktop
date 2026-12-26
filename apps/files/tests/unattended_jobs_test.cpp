#include "unattended_jobs.h"

#include <print>
#include <set>
#include <string>

namespace {
  using Change = UnattendedJobs::Change;
  int failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "unattended_jobs_test: {}", what);
      ++failures;
    }
  }

  FileOpsClient::Job job(const std::string& path, const std::string& state) {
    FileOpsClient::Job j;
    j.path = path;
    j.state = state;
    return j;
  }
} // namespace

int main() {
  std::set<std::string> cancelled;
  const auto cancel = [&](const std::string& path) { cancelled.insert(path); };
  UnattendedJobs jobs;
  const auto leave = [&](const std::string& path, const std::string& state) {
    const auto known = job(path, state);
    jobs.leave(path, &known, cancel);
  };

  // The last window closes: a copy goes on, one that waits for the person does not.
  leave("/copy", "running");
  leave("/asks", "conflict");
  leave("/paused", "paused");
  jobs.leave("/new", nullptr, cancel);
  expect(cancelled == std::set<std::string>{"/asks", "/paused"}, "closing the window cancels the wrong jobs");
  cancelled.clear();

  expect(jobs.changed(job("/copy", "running"), cancel) == Change::None, "progress ends a job");
  expect(jobs.changed(job("/copy", "done"), cancel) == Change::Ended && cancelled.empty(), "a copy does not end as done");
  expect(jobs.changed(job("/copy", "done"), cancel) == Change::None, "a copy ends twice");
  expect(jobs.changed(job("/of-another-app", "conflict"), cancel) == Change::None && cancelled.empty(),
         "another app's job is cancelled");

  // A question comes up later: the job ends, once.
  expect(jobs.changed(job("/new", "conflict"), cancel) == Change::Stopped, "a later question is not seen");
  expect(cancelled == std::set<std::string>{"/new"}, "a job that asks nobody goes on");
  cancelled.clear();
  expect(jobs.changed(job("/new", "conflict"), cancel) == Change::None && cancelled.empty(), "a job is cancelled twice");
  expect(jobs.changed(job("/new", "cancelled"), cancel) == Change::Ended, "what a stopped job had changed cannot be undone");
  expect(jobs.changed(job("/asks", "cancelled"), cancel) == Change::Ended, "a job that waited is lost for Undo");
  expect(jobs.changed(job("/new", "cancelled"), cancel) == Change::None, "a stopped job ends twice");

  leave("/next", "running");
  expect(jobs.take() == std::set<std::string>{"/next"} && jobs.take().empty(), "the next window does not get the job");
  expect(jobs.changed(job("/next", "conflict"), cancel) == Change::None && cancelled.empty(),
         "a question that a window can ask cancels the job");
  if (failures == 0) {
    std::println("unattended_jobs_test: all passed");
  }
  return failures == 0 ? 0 : 1;
}
