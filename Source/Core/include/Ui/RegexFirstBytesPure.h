#pragma once

#include <bitset>
#include <cstddef>
#include <string>

// Which bytes can a match of a token pattern start with?
//
// CodeColorView tries every pattern of a language at every byte of a code block that another person
// wrote. A std::regex call costs an allocation and more, so a block of bytes that no pattern accepts
// used to cost hundreds of thousands of calls on the draw path. With this set, one table lookup
// answers most of them.

namespace smatchet {
namespace code_color {

using ByteSet = std::bitset<256>;

/// Reads an ECMAScript pattern far enough to collect its possible first bytes. The set is never too
/// small: whatever this reader does not know (look-ahead, back-references, named classes, ...) and a
/// pattern that can match nothing at all give the full set, which only costs a regex call.
class RegexFirstBytesReader {
  public:
    explicit RegexFirstBytesReader(const std::string& pattern) : pattern_(pattern) {}

    ByteSet Read() {
        const Piece whole = ReadAlternatives(0);
        if (unknown_ || pos_ != pattern_.size() || whole.CanBeEmpty) {
            return ByteSet().set();
        }
        return whole.First;
    }

  private:
    struct Piece {
        ByteSet First;
        bool CanBeEmpty = false;
    };

    static constexpr int kMaxGroupDepth = 8;

    bool AtEnd() const { return pos_ >= pattern_.size(); }
    bool NextIs(char c) const { return !AtEnd() && pattern_[pos_] == c; }

    /// The next pattern byte. Running out, or a byte outside ASCII, makes the whole pattern unknown.
    unsigned char Take() {
        if (AtEnd()) {
            unknown_ = true;
            return 0;
        }
        const unsigned char c = static_cast<unsigned char>(pattern_[pos_++]);
        if (c >= 0x80) {
            unknown_ = true;
        }
        return c;
    }

    static void AddRange(ByteSet& set, unsigned first, unsigned last) {
        for (unsigned b = first; b <= last && b < 256; ++b) {
            set.set(b);
        }
    }

    Piece ReadAlternatives(int depth) {
        Piece all = ReadSequence(depth);
        while (!unknown_ && NextIs('|')) {
            ++pos_;
            const Piece next = ReadSequence(depth);
            all.First |= next.First;
            all.CanBeEmpty = all.CanBeEmpty || next.CanBeEmpty;
        }
        return all;
    }

    Piece ReadSequence(int depth) {
        Piece sequence;
        sequence.CanBeEmpty = true;
        while (!unknown_ && !AtEnd() && !NextIs('|') && !NextIs(')')) {
            Piece atom = ReadAtom(depth);
            ReadQuantifier(atom);
            if (sequence.CanBeEmpty) {
                sequence.First |= atom.First;
                sequence.CanBeEmpty = atom.CanBeEmpty;
            }
        }
        return sequence;
    }

    Piece ReadAtom(int depth) {
        Piece atom;
        const unsigned char c = Take();
        switch (c) {
        case '(':
            if (depth >= kMaxGroupDepth || NextIs('?')) {
                unknown_ = true;
                return atom;
            }
            atom = ReadAlternatives(depth + 1);
            if (Take() != ')') {
                unknown_ = true;
            }
            return atom;
        case '[':
            atom.First = ReadClass();
            return atom;
        case '\\':
            atom.First = ReadEscape();
            return atom;
        case '^':
        case '$':
            atom.CanBeEmpty = true;
            return atom;
        case '.':
            atom.First.set();
            return atom;
        case '*':
        case '+':
        case '?':
        case '{':
            unknown_ = true;
            return atom;
        default:
            atom.First.set(c);
            return atom;
        }
    }

    void ReadQuantifier(Piece& atom) {
        if (NextIs('*') || NextIs('?')) {
            atom.CanBeEmpty = true;
            ++pos_;
        } else if (NextIs('+')) {
            ++pos_;
        } else if (NextIs('{')) {
            ++pos_;
            // {0}, {0,3}, {00,}: only a leading zero can mean "none".
            atom.CanBeEmpty = atom.CanBeEmpty || NextIs('0');
            while (!unknown_ && Take() != '}') {
            }
        } else {
            return;
        }
        if (NextIs('?')) {
            ++pos_; // the lazy form
        }
    }

    ByteSet ReadEscape() {
        ByteSet set;
        const unsigned char c = Take();
        // A locale may count bytes above ASCII as space, digit or letter.
        switch (c) {
        case 'd':
            AddRange(set, '0', '9');
            AddRange(set, 0x80, 0xFF);
            return set;
        case 's':
            AddRange(set, '\t', '\r');
            set.set(' ');
            AddRange(set, 0x80, 0xFF);
            return set;
        case 'D':
        case 'S':
        case 'W':
        case 'w':
            return set.set(); // more than they match, but only at this place in the pattern
        case 't':
            set.set('\t');
            return set;
        case 'n':
            set.set('\n');
            return set;
        case 'r':
            set.set('\r');
            return set;
        default:
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
                unknown_ = true;
            }
            set.set(c);
            return set;
        }
    }

    ByteSet ReadClass() {
        ByteSet set;
        const bool negated = NextIs('^');
        if (negated) {
            ++pos_;
        }
        if (NextIs(']')) {
            unknown_ = true;
        }
        while (!unknown_ && !NextIs(']')) {
            const unsigned char c = Take();
            if (c == '[' && (NextIs(':') || NextIs('.') || NextIs('='))) {
                unknown_ = true;
            } else if (c == '\\') {
                const ByteSet escaped = ReadEscape();
                // Class escapes are read as more than they match, so what a negation leaves would be too little.
                unknown_ = unknown_ || (negated && escaped.count() != 1);
                // A range that starts with an escape is not read.
                unknown_ = unknown_ || (NextIs('-') && pos_ + 1 < pattern_.size() && pattern_[pos_ + 1] != ']');
                set |= escaped;
            } else if (NextIs('-') && pos_ + 1 < pattern_.size() && pattern_[pos_ + 1] != ']') {
                ++pos_;
                const unsigned char last = Take();
                unknown_ = unknown_ || last == '\\' || last == '[' || last < c;
                AddRange(set, c, last);
            } else {
                set.set(c);
            }
        }
        (void)Take(); // the ']'
        return negated ? ~set : set;
    }

    const std::string pattern_;
    std::size_t pos_ = 0;
    bool unknown_ = false;
};

/// The bytes a match of `pattern` can start with; every byte when that is not known.
inline ByteSet RegexFirstBytes(const std::string& pattern) { return RegexFirstBytesReader(pattern).Read(); }

} // namespace code_color
} // namespace smatchet
