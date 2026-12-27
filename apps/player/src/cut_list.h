#pragma once

#include "video_cut.h"

#include <cstddef>
#include <filesystem>
#include <vector>

// The pieces of a new video in their order, with undo. Times without a file are the new video's own.
struct CutPiece {
  int id = 0; // stays with a piece; the second half of a split is a new one
  std::filesystem::path file;
  video_cut::Facts facts;
  double from = 0.0; // seconds in the file
  double to = 0.0;
  video_cut::View view; // the same for all pieces of a file
  [[nodiscard]] double length() const { return to - from; }
  bool operator==(const CutPiece& other) const {
    return id == other.id && file == other.file && from == other.from && to == other.to && view == other.view;
  }
};

class CutList {
public:
  static constexpr double kShortest = 0.1; // seconds: what is left of a piece can still be seen and taken hold of
  enum class End { From, To };
  struct Place {
    std::size_t piece = 0;
    double time = 0.0; // in its file
  };

  CutList(std::filesystem::path file, const video_cut::Facts& facts);

  [[nodiscard]] const std::vector<CutPiece>& pieces() const { return m_now.pieces; }
  [[nodiscard]] std::size_t picked() const { return m_now.picked; }
  void pick(std::size_t index);
  [[nodiscard]] double length() const;
  [[nodiscard]] double begins(std::size_t index) const;
  [[nodiscard]] Place at(double time) const;
  [[nodiscard]] double timeOf(const Place& place) const;

  // Behind the picked piece; the new one is picked then.
  void add(std::filesystem::path file, const video_cut::Facts& facts);
  // Cuts one piece in two at a time of its file and picks the second. False where a half would be too short.
  [[nodiscard]] bool canSplit(const Place& place) const;
  bool split(const Place& place);
  [[nodiscard]] bool canRemove() const { return m_now.pieces.size() > 1; }
  bool remove(std::size_t index);
  bool move(std::size_t index, int by);
  // A drag calls hold() once, then trim() or show() for each step: one undo takes all of them back.
  void hold();
  void trim(std::size_t index, End end, double time);
  // Every piece of a file shows this of it.
  void show(const std::filesystem::path& file, const video_cut::View& view);
  // After the last step. True when nothing changed: then there is nothing to take back either.
  bool settle();

  [[nodiscard]] bool canUndo() const { return !m_before.empty(); }
  [[nodiscard]] bool canRedo() const { return !m_after.empty(); }
  bool undo();
  bool redo();
  // Counts every change: an answer from a worker is for the list it was asked for.
  [[nodiscard]] std::size_t revision() const { return m_revision; }

  // For the cutter: halves that still follow each other are one part.
  [[nodiscard]] std::vector<video_cut::Part> parts() const;
  // Something else than the whole file it began with.
  [[nodiscard]] bool changed() const;
  // All of the file it began with, however it is turned or cropped.
  [[nodiscard]] bool whole() const;

private:
  struct State {
    std::vector<CutPiece> pieces;
    std::size_t picked = 0;
  };
  void change();

  State m_now;
  std::vector<State> m_before;
  std::vector<State> m_after;
  std::filesystem::path m_first;
  double m_firstLength;
  std::size_t m_revision = 0;
  int m_lastId = 0;
};

// Where the pieces stand on a strip. What was cut off before the first and behind the last one stays beside them, up to a
// part of the strip: an end can be drawn out again, and each new look at a long film is a closer one.
struct CutLayout {
  struct Span {
    float x = 0.0F;
    float width = 0.0F;
    [[nodiscard]] float right() const { return x + width; }
  };
  std::vector<Span> spans;
  float lead = 0.0F; // width of the rest before the first piece
  float tail = 0.0F;

  static CutLayout fit(const CutList& list, float width, float gap, float shortest);
  // While an end is dragged nothing is scaled: the piece's other end stays, and the pieces beside the moving one follow it.
  [[nodiscard]] static CutLayout dragged(const CutLayout& held, const std::vector<CutPiece>& before, const CutList& list,
                                         std::size_t index, CutList::End end, float gap);

  [[nodiscard]] float xOf(const CutList& list, const CutList::Place& place) const;
  // The nearest place of a piece.
  [[nodiscard]] CutList::Place placeAt(const CutList& list, float x) const;
};
