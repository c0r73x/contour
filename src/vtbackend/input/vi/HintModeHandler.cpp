// SPDX-License-Identifier: Apache-2.0
#include <vtbackend/input/vi/HintModeHandler.hpp>

#include <vtbackend/core/Hyperlink.hpp>

#include <algorithm>
#include <cctype>
#include <optional>
#include <ranges>
#include <utility>

using namespace std;

namespace vtbackend
{

std::string normalizeHintAlphabet(std::string_view alphabet)
{
    auto result = std::string {};
    for (auto ch: alphabet)
    {
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch - 'A' + 'a');
        // Printable ASCII only, and never a key hint mode itself reads (Esc, Backspace) or a space.
        if (ch <= ' ' || ch > '~')
            continue;
        if (result.find(ch) == std::string::npos)
            result += ch;
    }
    if (result.size() < 2)
        return std::string { DefaultHintAlphabet };
    return result;
}

HintModeHandler::HintModeHandler(Executor& executor): _executor { executor }
{
}

std::vector<std::size_t> HintModeHandler::patternIndicesOf(HintPatternSet const& patterns)
{
    if (!patterns.table)
        return {};
    auto const table = patterns.table->patterns();
    auto const taking = [&](LinkPattern const& pattern) {
        return patterns.names.empty()
               || std::ranges::find(patterns.names, pattern.name) != patterns.names.end();
    };
    auto indices = std::vector<std::size_t> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, table.size()))
        if (taking(table[index]))
            indices.push_back(index);
    return indices;
}

void HintModeHandler::rescanLines(HintScanArea const& area)
{
    _filter.clear();
    _allMatches.clear();
    _filteredMatches.clear();

    // Match against logical lines, not physical rows: a URL broken across a wrap is one match. The scan text
    // maps every match back to its cells, wide characters and clusters included. Only the patterns the
    // session asked for run.
    ++_scanCount;
    auto const& table = *_patterns.table;
    for (auto const& logical: joinLogicalLines(area.rows, area.continuesBelow, MaxScanCells))
    {
        // A match starts on one of the text's rows, so text with no row that can carry a label holds no match
        // to offer: skip it before running any regex. Its rows are consecutive, so testing the ends suffices.
        if (logical.rowCount() == 0)
            continue;
        auto const top = logical.lineOf(0);
        auto const bottom = logical.lineOf(logical.rowCount() - 1);
        if (bottom < area.labelableRows.first || area.labelableRows.last < top)
            continue;

        for (auto const& candidate: findLinks(logical,
                                              table,
                                              _patternIndices,
                                              PatternSelection::All,
                                              LinkOverlap::Keep,
                                              PathPatterns::Included))
        {
            auto const start = CellLocation { .line = logical.lineOf(candidate.first.row),
                                              .column = candidate.first.column };

            // The label is drawn at the match start, so a match starting on a row that cannot carry one could
            // never be selected: do not offer it. Tested before resolving, which may go to the filesystem.
            if (!area.labelableRows.contains(start.line))
                continue;

            // A match whose printed text chose a scheme no link may open is offered to copy all the same, as
            // printed; only a match that may be opened is resolved.
            auto target = candidate.opening == LinkOpening::Refused || !_patterns.resolve
                              ? std::optional { printedLinkTarget(candidate) }
                              : _patterns.resolve(candidate, start.line);
            if (!target)
                continue;

            // Copy, Paste and Select take the text as printed, a path the absolute form it resolved to; only
            // Open takes a template's expansion.
            auto matchedText = candidate.kind == LinkKind::Path ? target->target : candidate.text;
            _allMatches.push_back(HintMatch {
                .label = {},
                .matchedText = std::move(matchedText),
                .target = std::move(*target),
                .opening = candidate.opening,
                .start = start,
                .end = CellLocation { .line = logical.lineOf(candidate.last.row),
                                      .column = candidate.last.column },
            });
        }
    }

    // Sort matches in reading order, longer matches first at the same start. CellLocation's
    // defaulted operator<=> compares line before column, so it already is reading order.
    ranges::sort(_allMatches, [](auto const& a, auto const& b) {
        if (a.start != b.start)
            return a.start < b.start;
        return b.end < a.end; // Longer match first at the same start position.
    });

    // Remove duplicate matches (same text at same position).
    auto const [eraseBegin, eraseEnd] = ranges::unique(
        _allMatches, [](auto const& a, auto const& b) { return a.start == b.start && a.end == b.end; });
    _allMatches.erase(eraseBegin, eraseEnd);

    // Remove overlapping matches — keep the longer (earlier) match at each position. The list is
    // sorted, so only the last kept match can overlap, and comparing whole positions rather than
    // columns makes this hold across a wrap boundary too.
    {
        auto kept = vector<HintMatch>();
        kept.reserve(_allMatches.size());
        for (auto& match: _allMatches)
        {
            if (!kept.empty() && match.start <= kept.back().end)
                continue; // Overlap detected — skip the shorter/later match.
            kept.push_back(std::move(match));
        }
        _allMatches = std::move(kept);
    }

    assignLabels();
    _filteredMatches = _allMatches;
}

void HintModeHandler::activate(HintScanArea const& area,
                               HintPatternSet patterns,
                               HintAction action,
                               std::string_view alphabet)
{
    _action = action;
    _alphabet = normalizeHintAlphabet(alphabet);
    _patterns = std::move(patterns);
    _patternIndices = patternIndicesOf(_patterns);
    rescanLines(area);

    _active = true;
    _executor.onHintModeEntered();
    _executor.requestRedraw();
}

void HintModeHandler::refresh(HintScanArea const& area)
{
    rescanLines(area);
}

void HintModeHandler::applyScroll(LineOffset lines, LineCount historyLineCount)
{
    if (!_active)
        return;

    // The oldest row still in the buffer; anything above it has scrolled out for good.
    auto const top = -historyLineCount.as<LineOffset>();

    // Scrolling changes only positions, never labels, so the label-prefix filter membership is
    // unchanged: shift both lists in place rather than re-filtering _allMatches into _filteredMatches
    // (which would deep-copy every surviving match's strings on each scrolled line).
    auto const shiftAndPrune = [top, lines](std::vector<HintMatch>& matches) {
        for (auto& match: matches)
        {
            match.start.line -= lines;
            match.end.line -= lines;
        }
        std::erase_if(matches, [top](auto const& match) { return match.start.line < top; });
    };
    shiftAndPrune(_allMatches);
    shiftAndPrune(_filteredMatches);

    if (_allMatches.empty())
    {
        deactivate();
        return;
    }

    _executor.requestRedraw();
}

void HintModeHandler::deactivate()
{
    if (!_active)
        return;

    _active = false;
    _filter.clear();
    _allMatches.clear();
    _filteredMatches.clear();
    _executor.onHintModeExited();
    _executor.requestRedraw();
}

bool HintModeHandler::processInput(char32_t ch)
{
    if (!_active)
        return false;

    // Escape cancels hint mode.
    if (ch == U'\x1B')
    {
        deactivate();
        return true;
    }

    // Backspace removes last filter character.
    if (ch == U'\x08' || ch == U'\x7F')
    {
        if (!_filter.empty())
        {
            _filter.pop_back();
            updateFilteredMatches();
            _executor.requestRedraw();
        }
        return true;
    }

    // Only accept characters of the label alphabet (case-insensitively: it is stored lowercase).
    if (ch >= U'A' && ch <= U'Z')
        ch = ch - U'A' + U'a'; // Normalize to lowercase.

    if (ch > U'~' || _alphabet.find(static_cast<char>(ch)) == std::string::npos)
        return true; // Ignore input that no label contains.

    _filter += static_cast<char>(ch);
    updateFilteredMatches();

    // Auto-select when exactly one match remains.
    if (_filteredMatches.size() == 1 && _filteredMatches[0].label == _filter)
    {
        auto match = std::move(_filteredMatches[0]);
        auto const action = _action;
        deactivate();
        _executor.onHintSelected(match, action);
        return true;
    }

    // If no matches remain, deactivate.
    if (_filteredMatches.empty())
    {
        deactivate();
        return true;
    }

    _executor.requestRedraw();
    return true;
}

void HintModeHandler::assignLabels()
{
    auto const matchCount = _allMatches.size();
    if (matchCount == 0)
        return;

    auto const& alphabet = _alphabet;
    auto const radix = alphabet.size();

    // The narrowest width that can name every match, radix labels per character. Every label gets the
    // same width so none is a prefix of another, which is what lets progressive filtering
    // auto-select the moment the typed prefix is unique.
    auto labelWidth = size_t { 1 };
    for (auto capacity = radix; capacity < matchCount; capacity *= radix)
        ++labelWidth;

    for (auto const i: std::views::iota(size_t { 0 }, matchCount))
    {
        auto label = string(labelWidth, alphabet.front());
        auto rest = i;
        for (auto digit = labelWidth; digit > 0; --digit)
        {
            label[digit - 1] = alphabet[rest % radix];
            rest /= radix;
        }
        _allMatches[i].label = std::move(label);
    }
}

void HintModeHandler::updateFilteredMatches()
{
    _filteredMatches.clear();
    std::ranges::copy_if(_allMatches, std::back_inserter(_filteredMatches), [this](auto const& m) {
        return m.label.starts_with(_filter);
    });
}

} // namespace vtbackend
