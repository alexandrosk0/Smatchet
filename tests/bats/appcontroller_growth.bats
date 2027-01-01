#!/usr/bin/env bats
# appcontroller_growth.bats — what scripts/dev/check-appcontroller-growth.py counts as growth of
# AppController, what it leaves alone, and that a check that could not run is an error.

REPO_TMP=""
HEADER="Source/Core/include/AppController.h"
IMPL="Source/Core/src/AppControllerImpl.h"

setup() {
    ROOT="$(git rev-parse --show-toplevel)"
    REPO_TMP="$(cd "$(mktemp -d)" && pwd -P)"
    git init --quiet -b develop "$REPO_TMP"
    git -C "$REPO_TMP" config user.email t@t
    git -C "$REPO_TMP" config user.name t
    mkdir -p "$REPO_TMP/scripts/dev" "$REPO_TMP/Source/Core/include" "$REPO_TMP/Source/Core/src"
    cp "$ROOT/scripts/dev/check-appcontroller-growth.py" "$REPO_TMP/scripts/dev/"
    cat > "$REPO_TMP/$HEADER" <<'CPP'
#ifndef APP_CONTROLLER_H
#define APP_CONTROLLER_H
#include <mutex>
class AppController;
class AppController : public IThreading,
                      public IMeta {
    friend class Adapter;

  public:
    AppController();
    ~AppController() override;
    struct Impl;
    using Result = ::Result;
    bool IsReady() const { return ready_ < 3 && !closing_.load(); }
    template <typename T> T Get(const std::map<std::string, T>& from) const;
    // PUBLIC-SLOT

  private:
    void Hidden_(int a);
    struct Row {
        int Count = 0;
        std::string Name;
    };
    std::map<std::string, std::vector<int>> rows_;
    int ready_ = 0; ///< a comment; with a semicolon
    std::atomic<bool> closing_{false};
    mutable std::mutex rowsMutex_;
#if defined(WITH_MCP)
    std::deque<std::string> log_;
#endif
    // PRIVATE-SLOT
    std::unique_ptr<Impl> impl_;
};
#endif
CPP
    cat > "$REPO_TMP/$IMPL" <<'CPP'
#include "AppController.h"
#if defined(WITH_LUA)
struct AppController::Impl : public IHost {
#else
struct AppController::Impl {
#endif
    explicit Impl(AppController& app) : app_(app), names_{"a", "b"} {}
    AppController& app_;
    std::vector<std::string> names_;
    // IMPL-SLOT
};
CPP
    git -C "$REPO_TMP" add -A
    git -C "$REPO_TMP" commit --quiet -m base
    git -C "$REPO_TMP" branch base-ref
}

teardown() {
    [ -z "$REPO_TMP" ] || rm -rf -- "${REPO_TMP:?}"
}

# put <SLOT> <text>: the fixture as committed, with <text> in place of the slot's comment line.
put() {
    git -C "$REPO_TMP" checkout --quiet base-ref -- Source
    python3 - "$REPO_TMP" "$1-SLOT" "$2" <<'PY'
import pathlib, sys
root, slot, text = sys.argv[1:]
hits = 0
for path in pathlib.Path(root, "Source").rglob("*.h"):
    old = path.read_text()
    hits += old.count("// " + slot)
    path.write_text(old.replace("// " + slot, text))
sys.exit(hits != 1)
PY
}

# swap <old> <new>: replaces a text that the header holds exactly once.
swap() {
    python3 - "$REPO_TMP/$HEADER" "$1" "$2" <<'PY'
import pathlib, sys
path, old, new = pathlib.Path(sys.argv[1]), sys.argv[2], sys.argv[3]
text = path.read_text()
path.write_text(text.replace(old, new))
sys.exit(text.count(old) != 1)
PY
}

check() {
    run python3 "$REPO_TMP/scripts/dev/check-appcontroller-growth.py" --base base-ref
}

red() { # <SLOT> <text> <expected line>
    put "$1" "$2"
    check
    if [ "$status" -ne 1 ] || [[ "$output" != *"$3"* ]]; then
        echo "expected growth ($3) for: $2"
        echo "status $status: $output"
        return 1
    fi
}

green() { # <SLOT> <text>
    put "$1" "$2"
    check
    if [ "$status" -ne 0 ]; then
        echo "expected no growth for: $2"
        echo "status $status: $output"
        return 1
    fi
}

broken() { # <expected message>
    check
    if [ "$status" -ne 2 ] || [[ "$output" != *"$1"* ]]; then
        echo "expected an error ($1); status $status: $output"
        return 1
    fi
}

@test "the unchanged tree passes" {
    check
    echo "$output"
    [ "$status" -eq 0 ]
    [[ "$output" == *"(8 data members, 2 synchronisation members, 5 public methods; none above the merge base)"* ]]
}

@test "a new data member is growth, in either class and in every form" {
    red PRIVATE 'int extra_ = 0;' 'data members: 8 at the merge base, 9 now'
    [[ "$output" == *"$HEADER:"*": extra_"* ]]
    red PUBLIC 'int extra_;' 'data members: 8'
    red IMPL 'std::string extra_;' 'data members: 8'
    red PRIVATE 'static constexpr int kExtra = 4;' ': kExtra'
    red PRIVATE 'std::function<void(int, bool)> extra_;' ': extra_'
    red PRIVATE 'void (*extra_)(int) = nullptr;' ': extra_'
    red PRIVATE 'int (&extra_)[4];' ': extra_'
    red PRIVATE 'int (Adapter::*extra_)(int) const = nullptr;' ': extra_'
    red PRIVATE 'std::map<int,
        std::vector<int>>
        extra_{
            {1, {2}}};' ': extra_'
    red PRIVATE 'unsigned extra_ : 3;' ': extra_'
    red PRIVATE 'struct Adapter* extra_ = nullptr;' ': extra_'
    red PRIVATE 'struct Extra { int a; } extra_;' ': extra_'
    red PRIVATE 'struct Row extra_{};' ': extra_'
    red PRIVATE 'alignas(64) char extra_[64];' ': extra_'
    red PRIVATE 'int extra_ GUARDED_BY(rowsMutex_) = 0;' ': extra_'
    red PRIVATE 'std::function<void()> extra_{[this](int a) { Hidden_(a); }};' ': extra_'
    red PRIVATE 'union { int extra_; };' ': extra_'
    red PRIVATE 'void (WINAPI* extra_)(int) = nullptr;' ': extra_'
    red PRIVATE 'void (__attribute__((cdecl)) *extra_)(int);' ': extra_'
    red PRIVATE 'static constexpr int MAX_EXTRA = 4;' ': MAX_EXTRA'
    red PRIVATE 'const unsigned long long extra_ = 1;' ': extra_'
    red PRIVATE 'typename Row::Kind extra_;' ': extra_'
    red PRIVATE '::ns::Type<int>::Inner* const extra_ = nullptr;' ': extra_'
    red PRIVATE 'const ::ns::Type extra_{};' ': extra_'
    red PRIVATE 'const std::size_t extra_ = sizeof(int) + static_cast<std::size_t>(A::B ? 1 : 2);' ': extra_'
    red PRIVATE 'std::function<int()> extra_ = [this]() -> int { return 1; };' ': extra_'
    red PRIVATE 'decltype(ready_) extra_ = 0;' ': extra_'
}

@test "two members in one declaration are two" {
    red PRIVATE 'int a_ = 1, b_{2};' 'data members: 8 at the merge base, 10 now'
    red PRIVATE 'bool a_ = A < 2, b_ = 3 > A;' 'data members: 8 at the merge base, 10 now'
    red PRIVATE 'int a_ = Max<int, 3>(1), (*b_)(int, int) = nullptr;' 'data members: 8 at the merge base, 10 now'
}

@test "a new synchronisation member is growth, in a nested type too" {
    red PRIVATE 'std::mutex extra_;' 'synchronisation members: 2 at the merge base, 3 now'
    red PRIVATE 'std::condition_variable extra_;' 'synchronisation members: 2'
    red PRIVATE 'std::atomic<std::uint64_t> extra_{0};' 'synchronisation members: 2'
    red PRIVATE 'std::atomic_bool extra_;' 'synchronisation members: 2'
    red PRIVATE 'std::shared_ptr<std::atomic<bool>> extra_;' 'synchronisation members: 2'
    red IMPL 'mutable std::shared_timed_mutex extra_;' 'synchronisation members: 2'
    red PRIVATE 'static std::atomic<int> LIVE_COUNT;' 'synchronisation members: 2'
    red PRIVATE 'struct Lane { std::mutex m; };' 'synchronisation members: 2'
    red PRIVATE 'struct alignas(64) Lane { std::mutex m; };' 'synchronisation members: 2'
    red PRIVATE 'typedef struct { std::mutex m; } Lane;' 'synchronisation members: 2'
    red PRIVATE 'using Lane = struct { std::mutex m; };' 'synchronisation members: 2'
    put PRIVATE 'struct Lane;'
    echo 'struct AppController::Lane : Base<int, 2>, Other { Lane(); std::mutex m; };' >> "$REPO_TMP/$HEADER"
    check
    [ "$status" -eq 1 ]
    [[ "$output" == *"synchronisation members: 2 at the merge base, 3 now"* ]]
}

@test "a plain member turned into an atomic is growth although the member count is flat" {
    swap 'int ready_ = 0;' 'std::atomic<int> ready_{0};'
    check
    [ "$status" -eq 1 ]
    [[ "$output" == *"synchronisation members: 2 at the merge base, 3 now"* ]]
    [[ "$output" != *"data members:"* ]]
}

@test "a new public method is growth, in either class and in every form" {
    red PUBLIC 'void Extra();' 'public methods: 5 at the merge base, 6 now'
    red PUBLIC 'bool IsReady(int) const;' ': IsReady'
    red PUBLIC 'static int Extra(int a = 3, int b = 4) { return a < b ? a : b; }' ': Extra'
    red PUBLIC 'virtual void Extra() = 0;' ': Extra'
    red PUBLIC 'std::function<void()> Extra(
        const std::string& name,
        int count)
        const
        override;' ': Extra'
    red PUBLIC 'template <typename A, typename B = std::vector<A>> void Extra(A, B);' ': Extra'
    red PUBLIC 'bool operator<(const AppController& other) const;' ': operator<'
    red PUBLIC 'void operator()(int a);' ': operator()'
    red PUBLIC 'explicit operator bool() const { return true; }' ': operatorbool'
    red PUBLIC 'SMATCHET_PRINTF_LIKE(2, 3) void Extra(const char* f, ...);' ': Extra'
    red PUBLIC 'auto Extra() const -> std::vector<int> { return {}; }' ': Extra'
    red PUBLIC 'void (*Extra())(int);' ': Extra'
    red PUBLIC 'operator std::map<std::string, std::vector<int>>() const;' ': operatorstd::map'
    red PUBLIC 'template <typename T, bool B = sizeof(T) >= 4> void Extra(T);' ': Extra'
    red PUBLIC 'SMATCHET_NODISCARD Result Extra() noexcept(true) override;' ': Extra'
    red PUBLIC 'using IMeta::Extra;' ': Extra'
    red PUBLIC 'using IMeta::operator=;' 'public methods: 5'
    red IMPL 'void Extra();' 'public methods: 5'
}

@test "a private method made public is growth" {
    swap '    void Hidden_(int a);' ''
    swap '// PUBLIC-SLOT' 'void Hidden_(int a);'
    check
    [ "$status" -eq 1 ]
    [[ "$output" == *"public methods: 5 at the merge base, 6 now"*": Hidden_"* ]]
}

@test "code of any #if branch counts" {
    red PRIVATE '#if defined(A)
    int same_;
#else
    int extra_;
#endif' 'data members: 8 at the merge base, 10 now'
}

@test "private methods, types, aliases, friends, deleted functions and comments are not growth" {
    green PRIVATE 'void Extra_(std::mutex& lock);'
    green PRIVATE 'void Extra_() { static std::mutex m; std::lock_guard<std::mutex> lock(m); }'
    green PRIVATE 'struct Extra { int a = 0; int b() const { return a; } };'
    green PRIVATE 'struct Extra;'
    green PRIVATE 'struct alignas(64) Extra { int a; };'
    green PRIVATE 'void Extra_(int Row::*field, int v);'
    green PRIVATE 'void Extra_(void (AppController::*fn)(int));'
    green PRIVATE 'void (*Extra_())(int);'
    green PRIVATE 'explicit AppController(int a) : ready_(a), rows_{{"a", {1}}} { Hidden_(a); }'
    green PRIVATE 'enum class Extra : std::uint8_t { A, B = 3 };'
    green PRIVATE 'enum Extra : int;'
    green PUBLIC 'friend bool operator==(const Row& a, const Row& b) { return a.Count == b.Count; }'
    green PUBLIC 'using Extra = std::function<void()>;'
    green PUBLIC 'typedef struct { int a; } Extra;'
    green PUBLIC 'typedef struct Extra { Extra(); int a; } Extra;'
    green PRIVATE 'auto Extra_() const -> const unsigned long& override;'
    green PUBLIC 'AppController(const AppController&) = delete;'
    green PUBLIC 'static_assert(sizeof(int) == 4, "a; b(");'
    green PRIVATE '// int extra_ = 0;'
    green PRIVATE '/* std::mutex extra_;
       std::atomic<int> b_; */'
    green PUBLIC '// void Extra(); \
    void StillAComment();'
    green PRIVATE '#if 0
    std::mutex extra_;
#endif'
    green PRIVATE "#if 0
    text that isn't code
#endif"
}

@test "a moved, reformatted or removed member is not growth" {
    # Moved within the class, reflowed over several lines, moved to the Impl, and gone for good.
    swap '    std::atomic<bool> closing_{false};' ''
    swap '// PRIVATE-SLOT' 'std::atomic<bool> closing_{false};'
    swap 'std::map<std::string, std::vector<int>> rows_;' 'std::map<
        std::string, // the key
        std::vector<int>
    >
        rows_;'
    swap 'bool IsReady() const {' 'bool
    IsReady()
        const
    {'
    swap '    mutable std::mutex rowsMutex_;' ''
    sed -i 's|// IMPL-SLOT|mutable std::mutex rowsMutex_;|' "$REPO_TMP/$IMPL"
    swap '    int ready_ = 0; ///< a comment; with a semicolon' ''
    check
    echo "$output"
    [ "$status" -eq 0 ]
    [[ "$output" == *"(7 data members, 2 synchronisation members, 5 public methods"* ]]
}

@test "the cap follows the merge base down" {
    sed -i '/ready_ = 0/d' "$REPO_TMP/$HEADER"
    git -C "$REPO_TMP" commit --quiet -am "one member fewer"
    git -C "$REPO_TMP" branch --force base-ref
    red PRIVATE 'int extra_;' 'data members: 7 at the merge base, 8 now'
}

@test "a marker covers its own declaration and only a new one" {
    local mark='// SMATCHET_DEVIATION(rule=app-controller-growth; reason=r; owner=o; revisit=never)'
    green PRIVATE "$mark
    std::mutex extra_;"
    green PUBLIC "void Extra(); $mark"
    green PUBLIC "$mark
    // more about it
    void Extra() {
    }"
    red PRIVATE "$mark
    int marked_;
    int extra_;" 'data members: 8 at the merge base, 9 now'
    red PRIVATE "int marked_; $mark
    int extra_;" ': extra_'
    red PRIVATE "${mark/app-controller-growth/duplication}
    int extra_;" ': extra_'
    # A marked declaration that is an old one with another parameter name makes no room either.
    put PUBLIC 'void Extra();'
    swap 'T Get(const std::map<std::string, T>& from) const;' "T Get(const std::map<std::string, T>& in) const; $mark"
    check
    [ "$status" -eq 1 ]
    [[ "$output" == *"public methods: 5 at the merge base, 6 now"* ]]
    green PUBLIC "bool IsReady(int a) const; $mark"
    # Marking an old member must not make room for a new one.
    put PRIVATE 'int extra_;'
    swap 'int ready_ = 0; ///< a comment; with a semicolon' "int ready_ = 0; $mark"
    check
    [ "$status" -eq 1 ]
}

@test "a missing file is an error, now or at the merge base" {
    git -C "$REPO_TMP" rm --quiet "$IMPL"
    broken "cannot read $IMPL"
    git -C "$REPO_TMP" commit --quiet -m "no impl"
    git -C "$REPO_TMP" branch --force base-ref
    git -C "$REPO_TMP" checkout --quiet HEAD~1 -- Source
    broken "git show"
}

@test "a missing merge base is an error" {
    run python3 "$REPO_TMP/scripts/dev/check-appcontroller-growth.py" --base no-such-ref
    [ "$status" -eq 2 ]
    [[ "$output" == *"merge-base no-such-ref HEAD failed"* ]]
    git -C "$REPO_TMP" checkout --quiet --orphan other
    git -C "$REPO_TMP" commit --quiet -m unrelated
    broken "merge-base base-ref HEAD failed"
}

@test "a class that is not found, empty or defined twice is an error" {
    echo '// nothing here' > "$REPO_TMP/$HEADER"
    broken "expected one definition of AppController, found 0"
    echo 'class AppController { public: void A(); };' > "$REPO_TMP/$HEADER"
    broken "found no data member in AppController"
    echo 'class AppController { int a_; };' > "$REPO_TMP/$HEADER"
    broken "found no public method in AppController"
    echo 'class AppController { int a_; }; class AppController { int b_; };' > "$REPO_TMP/$HEADER"
    broken "found 2"
}

@test "code the reader does not understand is an error" {
    put PRIVATE '#include "Members.inl"'
    broken "#include or a #define inside the class"
    put PRIVATE '#define FLAG(name) std::atomic<bool> name{false};
    FLAG(extra_)
#undef FLAG'
    broken "#include or a #define inside the class"
    put PRIVATE 'int a_, b_();'
    broken "two declarations in one statement"
    put PRIVATE 'void A_(), B_();'
    broken "two declarations in one statement"
    put PRIVATE '#if defined(A)
    int extra_;'
    broken "#if without #endif"
    put PRIVATE 'void A_() {'
    broken "never closed"
    put PRIVATE '#if defined(A)
    struct A {
#else
    int extra_; struct A {
#endif
    };'
    broken "also declares something"
    put PUBLIC '#if defined(A)
    struct A {
#else
    void Extra() {} struct A {
#endif
    };'
    broken "also declares something"
}

@test "the real header and Impl can be read" {
    run python3 "$ROOT/scripts/dev/check-appcontroller-growth.py" --list
    [ "$status" -eq 0 ]
    [[ "$output" == *"impl_"* ]]
}

@test "a macro that may declare members is an error" {
    local code
    for code in 'FLAG(extra_)' 'DeclareFlag(extra_) int alsoNew_ = 0;' 'Lockable(std::mutex, extra_);' \
        'EXTRA_STATE' 'EXTRA_STATE;' 'EXTRA_STATE int a_ = 0;' 'EXTRA_STATE std::string a_;' \
        'EXTRA_STATE void A_();' 'EXTRA_STATE using A = int;' 'EXTRA_STATE struct A { int a; };' \
        'EXTRA_STATE template <typename T> void A_(T);' 'EXTRA_STATE AppController(int);' 'EXTRA_STATE public:' \
        'int a_ EXTRA_STATE;' 'int a_{0} EXTRA_STATE;' 'int a_ FLAG(b_);' 'void A_() EXTRA_STATE;' \
        'int NAMED(a_);' 'std::string (a_);' 'void (SOME_CALL* a_)(int);' \
        'EXTRA_STATE static_assert(sizeof(int) == 4, "x");' 'EXTRA_STATE ::T a_;' 'EXTRA_STATE ::T A_();' \
        'int a_[4] EXTRA_STATE;' 'int a_ = 0 EXTRA_STATE;' 'std::string a_ = "" EXTRA_STATE;' \
        'int a_ = f(1) EXTRA_STATE;' 'int a_ = b EXTRA_STATE;' 'void (*a_)(int) EXTRA_STATE;' \
        'int a_[4] FLAG(b_);' 'auto A_() -> int EXTRA_STATE;' 'AppController(int*) = delete EXTRA_STATE;' 'struct EXTRA_API A { int a; };'; do
        put PRIVATE "$code"
        check
        if [ "$status" -ne 2 ]; then
            echo "expected an error for: $code"
            echo "status $status: $output"
            return 1
        fi
    done
}
