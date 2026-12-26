#include "job_history.h"

#include <print>
#include <string>
#include <vector>

namespace {
  using Step = JobHistory::Step;
  using List = std::vector<std::string>;
  int failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "job_history_test: {}", what);
      ++failures;
    }
  }

  FileOpsClient::Job job(const std::string& path, const std::string& state = "done", bool undoable = true) {
    FileOpsClient::Job j;
    j.path = path;
    j.state = state;
    j.undoable = undoable;
    return j;
  }
} // namespace

int main() {
  {
    JobHistory h;
    expect(h.ended(job("/1")) && h.ended(job("/2")) && h.ended(job("/3")), "an undoable job cannot be undone");
    expect(!h.ended(job("/4", "failed")) && !h.ended(job("/5", "done", false)), "a job without an undo is listed");

    const auto third = h.take(Step::Undo);
    expect(third.has_value() && third->job == "/3", "Undo does not take the newest job");
    // The call timed out; the daemon still has the job.
    const auto still = job("/3");
    h.refused(*third, &still);
    expect(h.jobs(Step::Undo) == List{"/1", "/2", "/3"}, "an undo that was refused is lost");

    // Two presses before the first answer, both refused, answers in any order.
    const auto a = h.take(Step::Undo);
    const auto b = h.take(Step::Undo);
    expect(a->job == "/3" && b->job == "/2", "a second press takes the same job");
    const auto second = job("/2");
    h.refused(*a, &still);
    h.refused(*b, &second);
    expect(h.jobs(Step::Undo) == List{"/1", "/2", "/3"}, "refused undos come back in another order");

    // Gone with an old daemon, or undone already: it must not block the older ones.
    h.refused(*h.take(Step::Undo), nullptr);
    expect(h.jobs(Step::Undo) == List{"/1", "/2"}, "a job that the daemon does not know stays");
    const auto used = job("/2", "done", false);
    h.refused(*h.take(Step::Undo), &used);
    expect(h.jobs(Step::Undo) == List{"/1"}, "a job with nothing to undo stays");
  }
  {
    JobHistory h;
    h.ended(job("/1"));
    const auto undo = h.take(Step::Undo);
    h.accepted(*undo, "/2");
    expect(!h.ended(job("/2")), "an undo offers Undo");
    expect(h.jobs(Step::Undo).empty() && h.jobs(Step::Redo) == List{"/2"}, "an undo does not feed Redo");
    const auto redo = h.take(Step::Redo);
    const auto kept = job("/2");
    h.refused(*redo, &kept);
    expect(h.jobs(Step::Redo) == List{"/2"} && h.jobs(Step::Undo).empty(), "a redo that was refused is lost");
    // Retry in the message of the refusal.
    h.accepted(*redo, "/3");
    expect(h.jobs(Step::Redo).empty(), "a redo that a retry started stays listed");
    expect(h.ended(job("/3")) && h.jobs(Step::Undo) == List{"/3"}, "a redo does not feed Undo");
    h.accepted(*h.take(Step::Undo), "/4");
    h.ended(job("/4"));
    h.ended(job("/5"));
    expect(h.jobs(Step::Redo).empty() && h.jobs(Step::Undo) == List{"/5"}, "a new job does not end the redo history");
  }
  if (failures == 0) {
    std::println("job_history_test: all passed");
  }
  return failures == 0 ? 0 : 1;
}
