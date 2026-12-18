#pragma once

#include "InternedString.h"

#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

// StringInterner manages a table of unique strings.
// Returns only references / handles for the strings contained in the table.
// These references can be compared and hashed cheaply.
class StringInterner {
  public:
    StringInterner();

    // Copy; all StringRefs for o remain valid.
    StringInterner(const StringInterner &o);

    // Move; all StringRefs for o remain valid
    StringInterner(StringInterner &&o);

    // Get an interned string reference for s, insert into table if not already existing.
    // Thread-safe.
    InternedString add(const std::string &s);

    // Computed property names may come from tile data. A miss must not grow the table.
    std::optional<InternedString> find(const std::string &name) const {
        std::lock_guard lock(mutex);
        auto it = set.find(name);
        if (it == set.end()) return std::nullopt;
        return InternedString{it->idx};
    }

    // Batch add(), keeping the lock.
    template <typename InputIterator, typename OutputIterator>
    void add(InputIterator begin, InputIterator end, OutputIterator out) {
        std::lock_guard lock(mutex);
        for (auto it = begin; it != end; it++) {
            *out++ = addLocked(*it);
        }
    }

    // Inspect matching feature properties under one lock while tile loaders may intern new keys.
    template <typename Properties, typename Visitor>
    void visitPrefixedProperties(const Properties &properties, const std::string &prefix, Visitor visit) const {
        std::lock_guard lock(mutex);
        for (const auto &[key, value] : properties) {
            if (strings[key.id()].starts_with(prefix)) visit(key, value);
        }
    }

    // Return string for interned string reference s.
    // Thread-safe.
    const std::string &get(InternedString s) const {
        std::lock_guard lock(mutex);
        return strings[s.id()];
    }

  private:
    InternedString addLocked(const std::string &s);

  private:
    struct TableRef {
        InternedString::StringId idx;
    };

    const std::string &resolve(const TableRef &r) const {
        if (r.idx < strings.size()) {
            return strings[r.idx];
        } else {
            return *insertionCandidate;
        }
    }

    struct StringRefEqual {
        using is_transparent = void;
        StringInterner &interner;

        bool operator()(const std::string &lhs, const TableRef &rhs) const { return lhs == interner.resolve(rhs); }
        bool operator()(const TableRef &lhs, const std::string &rhs) const { return interner.resolve(lhs) == rhs; }
        bool operator()(const TableRef &lhs, const TableRef &rhs) const { return interner.resolve(lhs) == interner.resolve(rhs); }
    };

    struct StringRefHash {
        using is_transparent = void;
        StringInterner &interner;
        const std::hash<std::string> stringHash{};

        std::size_t operator()(const std::string &s) const { return stringHash(s); }
        std::size_t operator()(const TableRef &s) const { return stringHash(interner.resolve(s)); }
    };

  private:
    mutable std::mutex mutex;
    std::vector<std::string> strings;
    // Hash set of the strings contained in `strings`. This does not store
    // additional string data; the strings are defined by references into `strings`.
    std::unordered_set<TableRef, StringRefHash, StringRefEqual> set;

    // temporary value; this is the new string to be compared against, used in the StringRefCompare/Hash.
    // XXX Could be avoided with "heterogenous" lookup / insertion for unordered containers added only in c++23.
    const std::string *insertionCandidate = nullptr;
};
