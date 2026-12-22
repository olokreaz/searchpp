#pragma once
#include "semgraph/query.hpp"
#include <algorithm>
#include <cctype>
#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <iomanip>
#include <sstream>

namespace semgraph {
class SourceCursor {
  int line = 1, column = 0, left = 0, first = 1;
  ftxui::Box box;
  std::vector<Symbol> hits;
  size_t choice = 0;
  Position token;
  static bool identifier(unsigned char c) {
    return c >= 128 || std::isalnum(c) || c == '_';
  }
  static int next(const std::string &s, int i) {
    if (i >= int(s.size()))
      return s.size();
    do {
      ++i;
    } while (i < int(s.size()) && (s[i] & 0xc0) == 0x80);
    return i;
  }
  static int prev(const std::string &s, int i) {
    if (i <= 0)
      return 0;
    do {
      --i;
    } while (i && (s[i] & 0xc0) == 0x80);
    return i;
  }
  static std::string expand(std::string_view s) {
    std::string out;
    for (unsigned char c : s)
      if (c == '\t')
        out.append(4, ' ');
      else
        out += c < 32 ? ' ' : char(c);
    return out;
  }

public:
  const Symbol *target() const {
    return hits.empty() ? nullptr : &hits[choice];
  }
  Position position() const {
    return {token.file, line, column + 1};
  }
  void reset(Position p) {
    line = std::max(1, p.line);
    column = std::max(0, p.column - 1);
    left = 0;
    token = {};
    hits.clear();
  }
  void sync(const Query &q, const std::string &file, const std::vector<std::string> &lines) {
    if (lines.empty()) {
      hits.clear();
      return;
    }
    line = std::clamp(line, 1, int(lines.size()));
    auto &s = lines[line - 1];
    if (column >= int(s.size()))
      column = prev(s, s.size());
    while (column && (s[column] & 0xc0) == 0x80)
      --column;
    int start = column;
    if (!s.empty() && identifier(s[start]))
      while (start && identifier(s[start - 1]))
        --start;
    if (token.file != file || token.line != line || token.column != start + 1) {
      token = {file, line, start + 1};
      hits = q.symbolsAt(token);
      choice = 0;
    }
  }
  bool move(ftxui::Event e, const std::vector<std::string> &lines) {
    using namespace ftxui;
    if (lines.empty())
      return false;
    auto &s = lines[line - 1];
    if (e == Event::Character('j') || e == Event::ArrowDown)
      ++line;
    else if (e == Event::Character('k') || e == Event::ArrowUp)
      --line;
    else if (e == Event::CtrlD || e == Event::PageDown)
      line += 10;
    else if (e == Event::CtrlU || e == Event::PageUp)
      line -= 10;
    else if (e == Event::Character('h') || e == Event::ArrowLeft)
      column = prev(s, column);
    else if (e == Event::Character('l') || e == Event::ArrowRight)
      column = next(s, column);
    else if (e == Event::Character('0'))
      column = 0;
    else if (e == Event::Character('$'))
      column = prev(s, s.size());
    else if (e == Event::Character('G'))
      line = lines.size();
    else if (e == Event::Character('w')) {
      while (column < int(s.size()) && identifier(s[column]))
        ++column;
      while (column < int(s.size()) && !identifier(s[column]))
        ++column;
      if (column == int(s.size()) && line < int(lines.size())) {
        ++line;
        column = 0;
      }
    } else if (e == Event::Character('b')) {
      while (column && !identifier(s[column - 1]))
        --column;
      while (column && identifier(s[column - 1]))
        --column;
    } else if (e == Event::Tab && !hits.empty())
      choice = (choice + 1) % hits.size();
    else if (e.is_mouse() && box.Contain(e.mouse().x, e.mouse().y)) {
      auto m = e.mouse();
      if (m.button == Mouse::WheelDown)
        line += 3;
      else if (m.button == Mouse::WheelUp)
        line -= 3;
      else if (m.button == Mouse::Left && m.motion == Mouse::Pressed) {
        line = std::min(int(lines.size()), first + m.y - box.y_min);
        auto &row = lines[line - 1];
        int x = m.x - box.x_min - 8 + left;
        column = 0;
        while (column < int(row.size()) && x > 0) {
          int n = next(row, column);
          x -= string_width(expand(std::string_view(row).substr(column, n - column)));
          if (x < 0)
            break;
          column = n;
        }
      }
    } else
      return false;
    return true;
  }
  ftxui::Element excerpt(const std::vector<std::string> &lines, int width, int count) {
    using namespace ftxui;
    auto mint = Color::RGB(148, 226, 213), pink = Color::RGB(203, 166, 247),
         dark = Color::RGB(24, 24, 37);
    first = std::clamp(line - count / 2, 1, std::max(1, int(lines.size()) - count + 1));
    int x = lines.empty()
                ? 0
                : string_width(expand(std::string_view(lines[line - 1]).substr(0, column)));
    left = std::clamp(left, std::clamp(x - width + 14, 0, x), x);
    Elements rows;
    for (int n = first; n < first + count && n <= int(lines.size()); ++n) {
      std::ostringstream number;
      number << std::setw(6) << n << "  ";
      auto glyphs = Utf8ToGlyphs(expand(lines[n - 1]) + " ");
      std::string before, after, under = " ";
      for (int i = left; i < int(glyphs.size()) && i < left + width - 8; ++i) {
        if (n == line && i == x)
          under = glyphs[i];
        else
          (i < x ? before : after) += glyphs[i];
      }
      Elements parts{text(number.str()) | color(n == line ? pink : mint), text(before)};
      if (n == line)
        parts.push_back(text(under) | bgcolor(pink) | color(dark) | bold);
      parts.push_back(text(after));
      auto row = hbox(std::move(parts));
      rows.push_back(n == line ? row | bgcolor(Color::RGB(49, 50, 68)) : row);
    }
    return vbox(std::move(rows));
  }
  ftxui::Element render(const std::vector<std::string> &lines, int width, int height) {
    using namespace ftxui;
    auto mint = Color::RGB(148, 226, 213), pink = Color::RGB(203, 166, 247);
    auto label = target() ? std::to_string(choice + 1) + "/" + std::to_string(hits.size()) + "  " +
                                target()->kind + "  " + target()->name + "  " + target()->type
                          : "No indexed symbol here";
    return vbox(
        text(" " + std::to_string(line) + ":" + std::to_string(column + 1) + "  " + token.file) |
            color(pink),
        excerpt(lines, width, std::max(1, height - 3)) | flex | reflect(box),
        text(" " + label) | color(mint) | bold,
        text(
            " hjkl move   w/b word   Tab candidate   Enter inspect   v graph   o edit   Esc back"));
  }
};
} // namespace semgraph
