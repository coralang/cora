# Cora Compiler — Complete Design

**Version:** 1.0 · **Date:** December 2026
**Status:** Frozen design of record. Supersedes the AST/CIR sections in `CACHE.md` and the earlier design doc where they conflict.

---

## Table of Contents

1. [Overview](#1-overview)
2. [Key Decisions](#2-key-decisions)
3. [Token Structure](#3-token-structure)
4. [AST Structure](#4-ast-structure)
5. [CIR Structure](#5-cir-structure)
6. [AstGen — AST to CIR](#6-astgen--ast-to-cir)
7. [Pipeline and Caching](#7-pipeline-and-caching)
8. [Incremental Compilation](#8-incremental-compilation)
9. [Parallelism](#9-parallelism)
10. [Built-in Tools](#10-built-in-tools)
11. [Build System and Package Manager](#11-build-system-and-package-manager)
12. [Implementation Phases](#12-implementation-phases)
13. [Comparison with Zig](#13-comparison-with-zig)
14. [Invariants to Test Forever](#14-invariants-to-test-forever)

---

## 1. Overview

Cora is one binary that runs every command as a **graph of cached actions**. Each source file is lexed, parsed, and lowered to CIR **on its own, in any order**. Type checking and codegen run per module in dependency order, and a dependent is redone only when what it can see of a dependency changes. `build`, `run`, `test`, `check`, `fmt`, `vet`, `doc`, and the package manager all sit on that one graph.

```
src.cora
  │  lexer            (per-file, parallel)
  ▼
tokens[] ──► ┌─────────────┐
  │          │  fmt        │ (AST + Trivia)
  │ parser   │  vet        │ (AST walk; typed checks use TypeFacts)
  ▼          │  doc        │ (AST + Trivia)
Ast ───────► └─────────────┘
  │  AstGen           (per-file, parallel, allocation-free)
  ▼
CIR (chunked) ──► CAS  ← cache key: BLAKE3(semantic source + dialect + compiler)
  │  Sema            (per-module, needs dependency interfaces)
  ▼
AIR ──► obj ──► link ──► executable
```

The AST is the **tool representation**. The CIR is the **compiler representation**. Only Sema and later stages consume CIR; `fmt`, `vet`, `doc`, and the LSP never leave the AST layer.

---

## 2. Key Decisions

| # | Decision | Rationale |
|---|---|---|
| D1 | **AST is lossless** (Zig `std.zig.Ast`-style): `tokens + nodes + extra_data`. Comments and trailing commas are tokens; whitespace is not stored. | One representation serves compiler, formatter, vet, doc, LSP. |
| D2 | **CIR is the cross-SCC cacheable interface.** One CIR blob per file, chunked per declaration. Type IDs are content-hashed (structural). | Incrementality requires a serializable interface. |
| D3 | **Per-item `Opaque` vs `Transparent` body visibility.** Only `Transparent` bodies enter `iface_hash`. | Sound incremental cross-SCC compilation. |
| D4 | **`ConfigHash` in every cache key**: target triple, opt level, CPU features, ABI flags, compiler/sema/codegen versions. | Correctness across build configs. |
| D5 | **Per-function cache granularity** for bodies, per-file for interfaces. | One-line edits invalidate one function, not a whole file's dependents. |
| D6 | **`cora run` uses a CIR interpreter** (fast loop). Native builds use LLVM or C backend. | Solves incremental linking without a custom linker. |
| D7 | **`cora vet` runs on AST** (with optional `TypeFacts` side table), never on CIR/AIR. | Syntax-level checks need syntax-level tree. |
| D8 | **`cora fmt` is an AST walker over token indices**, idempotent by construction. | No CST, no re-lex. |
| D9 | **Per-SCC manifest files**, not one monolith. | Parallel-write safe, merge-conflict free. |
| D10 | **Package manager: content pinning only** (URL + BLAKE3 hash). No MVS, no semver solver, no build scripts in v1. | Reproducible, no registry needed. |
| D11 | **Language server is a separate binary** (`cora-analyzer`), reusing `Lexer`/`Parser`/`Ast` but not the SCC pipeline. | Compiler throughput vs. IDE latency are different problems. |
| D12 | **Vertical slice first**: whole pipeline end-to-end on one file *before* any cache or parallelism work. | The cache interface (CIR) is the riskiest part; validate it early. |

---

## 3. Token Structure

```cpp
using TokenIndex = std::uint32_t;
using ByteOffset = std::uint32_t;

enum class TokenTag : std::uint8_t {
    // keywords
    KwFn, KwPub, KwVar, KwConst, KwStruct, KwEnum, KwUnion,
    KwTrait, KwImpl, KwImport, KwExport, KwExtern,
    KwReturn, KwIf, KwElse, KwWhile, KwFor, KwMatch,
    KwBreak, KwContinue, KwDefer, KwErrDefer,
    KwTrue, KwFalse, KwNull, KwTry, KwCatch, KwOrelse, KwAs,
    KwMut, KwSelf, KwComptime,
    // punctuation
    LParen, RParen, LBrace, RBrace, LBracket, RBracket,
    Comma, Semi, Colon, ColonColon, Dot, DotDot, DotDotEq,
    Arrow, FatArrow, Eq, EqEq, Bang, BangEq,
    Lt, LtEq, Gt, GtEq, Plus, Minus, Star, Slash, Percent,
    Amp, Pipe, Caret, Tilde, AmpAmp, PipePipe,
    PlusEq, MinusEq, StarEq, SlashEq,
    Question, At, Hash, Underscore,
    // literals & identifiers
    Ident, LitInt, LitFloat, LitString, LitChar,
    // trivia
    Comment, DocComment,
    // synthetic
    Eof, Invalid,
};

struct TokenStream {
    std::vector<TokenTag>   tags;    // 1 B each
    std::vector<ByteOffset> starts;  // 4 B each, offset into source
};
```

| Property | Value | Why |
|---|---|---|
| Size per token | **5 bytes** | SoA eliminates alignment padding between `uint8_t` tag and `uint32_t` offset |
| End offset stored | **No** | Length is `starts[i+1] - starts[i]`, or a one-token re-lex for exact lexeme |
| Comments in stream | **Yes** | Formatter and doc generator need them; parser skips them |
| Whitespace in stream | **No** | Reconstructed by formatter from `TriviaTable` |
| Terminator | `Eof` last | Simplifies lookahead |

### Token accessor

```cpp
inline std::string_view tokenSlice(const TokenStream& ts,
                                   std::string_view src,
                                   TokenIndex i) noexcept {
    const ByteOffset start = ts.starts[i];
    const ByteOffset end   = (i + 1 < ts.starts.size())
                             ? ts.starts[i + 1]
                             : static_cast<ByteOffset>(src.size());
    return src.substr(start, end - start);
}
```

### Trivia table

```cpp
struct Trivia {
    TokenIndex    token;   // Comment/DocComment index
    std::uint32_t blanks;  // blank lines before it
};
struct TriviaTable {
    std::vector<Trivia> items;   // sorted by token index
};
```

Lives **outside** the hot columns. The parser never touches it. The formatter binary-searches by token index; the doc generator finds the doc comment above a declaration. 8 bytes per comment token — under 2% of the AST.

---

## 4. AST Structure

### 4.1 Node

```cpp
enum class NodeTag : std::uint8_t {
    Root,
    // declarations
    FnDecl, FnProto, FnBody, VarDecl, ConstDecl,
    StructDecl, EnumDecl, UnionDecl, TraitDecl, ImplBlock,
    ImportDecl, ExportDecl, ExternDecl,
    // statements
    Block, BlockEmpty, Return, BreakStmt, ContinueStmt,
    DeferStmt, ErrDeferStmt, IfStmt, IfElse, WhileStmt, ForStmt,
    MatchStmt, MatchArms, MatchArm, Assign, CompoundAssign, ExprStmt,
    // expressions
    Call, FieldAccess, Index, Deref, AddrOf,
    BinaryOp, UnaryOp, Grouped, TryExpr, CatchExpr, OrelseExpr,
    TupleLiteral, StructInit, ArrayInit,
    // literals
    LitInt, LitFloat, LitString, LitChar, LitBool, LitNull,
    // types
    TypeExpr, RefType, PtrType, ArrayType, FnType, GenericType,
    ErrorSet, ErrorUnion, IdentType,
    // names
    Ident,
    // synthetic
    Invalid,
};

inline constexpr std::uint32_t NONE = 0xFFFFFFFFu;

union NodeData {
    struct { std::uint32_t a, b; }              pair;
    struct { std::uint32_t lhs, rhs; }          binary;
    struct { std::uint32_t cond, then_blk; }    conditional;
    struct { std::uint32_t start, len; }        list;
    struct { std::uint32_t callee, extra; }     call;
    struct { std::uint32_t node, _pad; }        opt;
    struct { std::uint64_t value; }             u64;      // reserved
};
static_assert(sizeof(NodeData)  == 8);
static_assert(alignof(NodeData) == 4);

struct AstNodes {
    std::vector<NodeTag>    tags;        // 1 B
    std::vector<TokenIndex> main_token;  // 4 B
    std::vector<NodeData>   data;        // 8 B
};

struct AstExtra {
    std::vector<std::uint32_t> words;    // flat 32-bit pool
};

struct Ast {
    std::string_view        source;      // mmap'd; caller-owned
    TokenStream             tokens;
    TriviaTable             trivia;
    AstNodes                nodes;
    AstExtra                extra;
    std::vector<ParseError> errors;
    NodeIndex               root = NONE;

    TokenIndex firstToken(NodeIndex) const noexcept;
    TokenIndex lastToken (NodeIndex) const noexcept;
};
```

| Property | Value | Why |
|---|---|---|
| Size per node | **13 bytes** | 1 + 4 + 8, no padding in SoA form |
| Anchor position | `main_token` (the `fn`, the `if`, the ident) | One token is enough; spans are derived |
| `first_token` / `last_token` | **Not stored** | Derived by walking tree, O(depth) |
| Flag bits | **None** | `export`, `pub`, `mut` read from neighboring tokens |
| Discriminant | `tags` column | `NodeData` is a union; tag picks the member |
| Children order | Post-order | Every reference is a forward-free `u32` |

### 4.2 Tag → active member mapping

| `NodeTag` | Active member | Semantics |
|---|---|---|
| `BinaryOp` | `.binary` | `lhs`, `rhs` node indices |
| `IfElse`, `WhileStmt`, `ForStmt` | `.conditional` | `cond`, `then_blk` |
| `Grouped` | `.opt` | inner expr; `_pad = NONE` |
| `FnDecl` | `.pair` | `a = proto`, `b = body or NONE` |
| `Call` | `.call` | `callee`, `extra` offset |
| `Block`, `FnProto`, `StructDecl`, `MatchArms`, … | `.list` | `start`/`len` into `extra.words` |
| `Ident`, literals, `Invalid` | `.pair` | `{ NONE, NONE }`; payload in `main_token` |

### 4.3 Extra data layout (examples)

`Call` with three args:
```
data = { callee: node_idx, extra: k }
extra[k + 0] = 3
extra[k + 1 .. k + 4] = [arg0, arg1, arg2]
```

`FnProto` (`fn foo(a: T, b: U) V`):
```
data = { start, len }
extra[start + 0] = return_type_node (or NONE)
extra[start + 1] = name_token
extra[start + 2 .. start + 2 + 2n] = (param_name_token, param_type_node) pairs
```

`Block` (`{ s1; s2; s3 }`):
```
data = { start, len }
extra[start .. start + len] = stmt_nodes
```

### 4.4 Typed views

```cpp
struct FnDeclView  { NodeIndex proto, body; bool has_body() const; };
struct FnProtoView { TokenIndex name_token; NodeIndex return_type;
                     std::span<const std::uint32_t> params; };
struct CallView    { NodeIndex callee; std::span<const NodeIndex> args; };
struct IfElseView  { NodeIndex cond, then_block, else_node; };
struct BinaryOpView{ NodeIndex lhs, rhs; TokenIndex op_token; };

FnDeclView   viewFnDecl  (const Ast&, NodeIndex);
FnProtoView  viewFnProto (const Ast&, NodeIndex);
CallView     viewCall    (const Ast&, NodeIndex);
IfElseView   viewIfElse  (const Ast&, NodeIndex);
BinaryOpView viewBinaryOp(const Ast&, NodeIndex);
```

Every view asserts the tag and returns a span or index set. Every tool goes through views; the union is never decoded by hand.

### 4.5 Position derivation

```cpp
TokenIndex Ast::firstToken(NodeIndex n) const noexcept;  // descend left spine
TokenIndex Ast::lastToken (NodeIndex n) const noexcept;  // descend right spine
```

O(depth), typically < 10. For leaf nodes the answer is `main_token`. For compound nodes, walker recurses into first/last child, or scans forward to matching bracket.

The alternative — storing two `u32`s per node — costs 8 bytes × node count (~2.3 MB on a 288k-node file) to save a handful of pointer-free comparisons. Not worth it.

### 4.6 Construction invariants

- **Post-order.** Parser emits children before parents. Every index in `data` and `extra` refers to a lower `NodeIndex`.
- **Full 8-byte init.** `NodeData` factories zero-init the union before writing the named member, so no uninitialized padding reaches serialization.
- **Error recovery.** Malformed input produces a well-formed `Ast` with `errors` populated. Missing tokens become zero-width `Invalid` nodes; sync points are `;`, `}`, `fn`, `pub`, `struct`, `enum`, `use`.
- **Depth limit.** Parser tracks recursion depth; beyond 512 it emits an error and a placeholder node, preventing stack overflow on adversarial input.

### 4.7 NodeData union — safety rules

1. **Write via factory, read via same member.** Every `switch` on `tag` reads the member the factory populated. No cross-member reads.
2. **Raw byte access uses `memcpy`, not a union member.**
   ```cpp
   inline std::array<uint8_t, 8> to_bytes(const NodeData& d) noexcept {
       std::array<uint8_t, 8> out;
       std::memcpy(out.data(), &d, 8);
       return out;
   }
   inline NodeData from_bytes(const uint8_t* p) noexcept {
       NodeData d;
       std::memcpy(&d, p, 8);
       return d;
   }
   ```
3. **Factories zero-init:**
   ```cpp
   inline NodeData nd_binary(uint32_t lhs, uint32_t rhs) noexcept {
       NodeData d{};  d.binary = {lhs, rhs};  return d;
   }
   ```

### 4.8 Size accounting (88 kLOC / 288k-node file)

| Column | Bytes |
|---|---|
| `tags` (288k × 1) | 288 KB |
| `main_token` (288k × 4) | 1.15 MB |
| `data` (288k × 8) | 2.30 MB |
| `extra` (est. 100k × 4) | 0.40 MB |
| `tokens` (400k × 5) | 2.00 MB |
| `trivia` (est. 10k × 8) | 0.08 MB |
| **Total** | **~6.2 MB** |

AoS with stored first/last (25 B/node, 12 B/token) is ~12 MB for the same file — this design halves it.

---

## 5. CIR Structure

### 5.1 Unit and chunk

CIR is per file, stored as **one chunk per top-level declaration**. Cross-declaration references are **never** chunk-local `Ref`s; they go through `DeclRef`.

```cpp
using Ref       = std::uint32_t;
using StringRef = std::uint32_t;

inline constexpr Ref VOID_REF     = 0xFFFFFFFFu;
inline constexpr Ref TRUE_REF     = 0xFFFFFFFEu;
inline constexpr Ref FALSE_REF    = 0xFFFFFFFDu;
inline constexpr Ref ZERO_REF     = 0xFFFFFFFCu;
inline constexpr Ref ONE_REF      = 0xFFFFFFFBu;
inline constexpr Ref RESERVED_MIN = 0xFFFFFFFBu;

inline bool isReserved(Ref r) noexcept     { return r >= RESERVED_MIN; }
inline bool isInstruction(Ref r) noexcept  { return r < RESERVED_MIN; }

struct InstData { std::uint32_t a, b; };
static_assert(sizeof(InstData) == 8);

enum class Op : std::uint8_t {
    Invalid = 0,
    // literals
    IntLiteral, FloatLiteral, StringLiteral, BoolLiteral, NullLiteral,
    // locals
    Alloca, Load, Store,
    // arithmetic / logic
    Add, Sub, Mul, Div, Mod, And, Or, Xor, Shl, Shr,
    Eq, Ne, Lt, Le, Gt, Ge, Not, Neg,
    // control flow
    Block, Loop, CondBr, Br, Ret, RunDefer,
    // calls
    Call, IntrinsicCall,
    // aggregates
    StructInit, FieldAccess, Index, TupleInit,
    // types (symbolic)
    TypeName, PtrType, RefType, ArrayType, FnType,
    // declarations
    Function, Param, DeclRef,
};

struct Chunk {
    std::uint32_t              decl_src_start;  // absolute byte offset
    std::vector<Op>            op;              // 1 B each
    std::vector<InstData>      data;            // 8 B each
    std::vector<std::uint32_t> src;             // 4 B each, offset within decl
    std::vector<std::uint32_t> extra;           // args, block members
    StringPool                 strings;         // chunk-local
};
```

| Property | Value | Why |
|---|---|---|
| Size per instruction | **13 bytes** | `op` (1) + `data` (8) + `src` (4) |
| Operand locality | **Chunk-local `Ref`s** | Editing one function leaves other chunks byte-identical |
| Block metadata | **Not stored** | Membership in `extra` as a length-prefixed slice |
| Type info | **Not stored** | Symbolic `TypeName` etc. ops; Sema resolves |
| File paths / IDs | **Not stored** | Determinism; cache keys depend on bytes only |
| Source locations | `src[i]` offset within declaration | Resolved to line:col via `Module::line_starts` |

### 5.2 Instruction encoding

| Op | `data.a` | `data.b` | `extra` |
|---|---|---|---|
| `IntLiteral` | low 32 bits | high 32 bits | — |
| `FloatLiteral` | `StringRef` (raw text) | length | — |
| `StringLiteral` | `StringRef` | length | — |
| `BoolLiteral` | `TRUE_REF` / `FALSE_REF` | — | — |
| `NullLiteral` | — | — | — |
| `TypeName` | `StringRef` | length | — |
| `PtrType`, `RefType` | pointee `Ref` | — | — |
| `ArrayType` | elem `Ref` | len `Ref` | — |
| `FnType` | ret `Ref` | — | `extra[0] = n`, then `param Ref`s |
| `Alloca` | type `Ref` | extra off | `extra[off] = name StringRef` |
| `Load` | ptr `Ref` | — | — |
| `Store` | target `Ref` | value `Ref` | — |
| `Add`…`Ge` | lhs `Ref` | rhs `Ref` | — |
| `Not`, `Neg` | operand `Ref` | — | — |
| `Call` | callee `Ref` | extra off | `extra[off] = n`, then `arg Ref`s |
| `Block`, `Loop` | extra off | — | `extra[off] = n`, then `member Ref`s |
| `CondBr` | cond `Ref` | extra off | `extra[off]` then, `extra[off+1]` else |
| `Ret` | value `Ref` or `VOID_REF` | — | — |
| `RunDefer` | block `Ref` | — | — |
| `StructInit` | type `Ref` | extra off | `(name StringRef, value Ref)` pairs |
| `FieldAccess` | base `Ref` | `StringRef` | — |
| `Index` | base `Ref` | index `Ref` | — |
| `Function` | extra off | — | `[name, ret, param_count, params…, body]` |
| `Param` | name `StringRef` | type `Ref` | — |
| `DeclRef` | name `StringRef` | `import_idx` or `NO_IMPORT` | — |

Reserved `Ref`s eliminate the need for constant instructions for `true`, `false`, `null`, `0`, and `1`.

### 5.3 String pool

```cpp
class StringPool {
public:
    StringRef intern(std::string_view s);
    std::string_view at(StringRef off) const noexcept;
    const std::vector<std::uint8_t>&  bytes()   const noexcept;
    const std::vector<std::uint32_t>& lengths() const noexcept;
    void loadFrom(const std::vector<std::uint8_t>&,
                  const std::vector<std::uint32_t>&);
};
```

**Per-chunk, not per-module.** A new name added to one function does not shift offsets in any other chunk. This is what makes editing one function leave every other chunk byte-identical.

### 5.4 Module

```cpp
inline constexpr std::uint32_t NO_DECL   = 0xFFFFFFFFu;
inline constexpr std::uint32_t NO_IMPORT = 0xFFFFFFFFu;

enum class DeclKind : std::uint8_t { Function, Type, Global, Test };

struct Decl {
    std::string                  name;
    DeclKind                     kind;
    bool                         is_export;
    std::array<std::uint8_t, 32> sig_hash;
    std::array<std::uint8_t, 32> body_hash;
    std::uint32_t                chunk_index;
};

struct Import { std::string name; };

struct Module {
    std::vector<std::uint32_t> line_starts;
    std::vector<Import>        imports;
    std::vector<Decl>          decls;
    std::vector<Chunk>         chunks;

    void locate(std::uint32_t decl_src_start, std::uint32_t src_off,
                std::uint32_t& line, std::uint32_t& col) const noexcept;
};
```

`Decl::chunk_index` is `NO_DECL` for declarations without a body (type names, imports, `extern fn`). `Decl::sig_hash` and `body_hash` are filled by Sema; AstGen leaves them zero.

### 5.5 Typed views

```cpp
struct CallView     { Ref callee; std::span<const Ref> args; };
struct FunctionView { StringRef name; Ref ret_type, body; };
struct CondBrView   { Ref cond, then_block, else_block; };
struct AllocaView   { Ref type; StringRef name; };
struct DeclRefView  { StringRef name; std::uint32_t import_idx; };

std::span<const Ref> viewBlock (const Chunk&, Ref block_ref);
CallView             viewCall  (const Chunk&, Ref call_ref);
FunctionView         viewFunction(const Chunk&, Ref fn_ref);
CondBrView           viewCondBr(const Chunk&, Ref br_ref);
AllocaView           viewAlloca(const Chunk&, Ref alloc_ref);
DeclRefView          viewDeclRef(const Chunk&, Ref ref);
```

### 5.6 Example — `fn g() i32 { x : i32 = 1; defer x = 2; return x; }`

| Ref | Op | `a` | `b` | extra |
|---|---|---|---|---|
| 0 | `TypeName` | `"i32"` | 3 | — |
| 1 | `Alloca` | `%0` | off | `["x"]` |
| 2 | `IntLiteral` | 1 | 0 | — |
| 3 | `Store` | `%1` | `%2` | — |
| 4 | `IntLiteral` | 2 | 0 | — |
| 5 | `Store` | `%1` | `%4` | — |
| 6 | `Block` | off | — | `[2, %4, %5]` (defer body) |
| 7 | `Load` | `%1` | — | — |
| 8 | `RunDefer` | `%6` | — | — |
| 9 | `Ret` | `%7` | — | — |
| 10 | `Block` | off | — | `[6, %1,%2,%3,%6,%7,%8,%9]` |
| 11 | `Function` | off | — | `["g", %0, 0, %10]` |

Total: 12 × 13 = **156 bytes** for the entire function.

Note that `Ret` reads `%7` (the load) **before** `RunDefer` runs `%6`. This is the required defer semantics: the return value is computed first, then deferred statements run.

### 5.7 Serialization

No paths, timestamps, or file IDs. Same source → same bytes anywhere.

```
Header (52 bytes):
  magic "CORA" (4)  version (4)  kind (4)  flags (4)
  payload_len (8)   digest BLAKE3(payload) (32)

Payload (LE, section-length-prefixed):
  line_starts     [u32 × n]
  imports         [length-prefixed strings]
  decls           [DeclRecord × n, plus name pool]
  chunks          [ChunkHeader × n_chunks, then concatenated payload]
    per chunk:
      decl_src_start u32
      op[]           [u8  × n_op]
      data[]         [u32 × 2 × n_op]
      src[]          [u32 × n_op]
      extra[]        [u32 × n_extra]
      strings        [lengths, then bytes]
```

On load: verify `digest`, then view sections in place (no copy if mmap'd). A mismatch is a cache miss — the blob is deleted.

### 5.8 Size accounting (248k instructions)

| Column | Bytes |
|---|---|
| `op` (248k × 1) | 248 KB |
| `data` (248k × 8) | 1.98 MB |
| `src` (248k × 4) | 0.99 MB |
| **Total** | **~3.2 MB** |

Old layout (node tree with spans and block metadata): ~19 MB. This design is **~6× smaller**.

---

## 6. AstGen — AST to CIR

### 6.1 What AstGen does and does not do

**Does:**
- Walks the AST.
- Resolves local names to `Alloca` refs (lexical scoping — no types involved).
- Emits `DeclRef` for names it cannot resolve locally; Sema links them.
- Records import names — Sema resolves paths.

**Does not:**
- Type checking.
- Import resolution.
- Name binding across modules.

This is what lets CIR depend **only** on source bytes, so two byte-identical files anywhere share a cache entry.

### 6.2 Key structural decisions

| Construct | Lowering |
|---|---|
| Function | One chunk; `Function` op last |
| Block | `Block` op whose members live in `extra` |
| `&&`, `\|\|` | Alloca temp + `CondBr` guard around right operand |
| `defer` | Separate `Block`; invoked by `RunDefer` on scope exit |
| `return e` | Compute `e` → `RunDefer` all frames → `Ret` |
| `break` / `continue` | `RunDefer` frames up to loop depth, then `Break`/`Continue` |
| Tail expression in fn body | Compute → `RunDefer` → `Ret` |
| `match` | Chain of `CondBr` on scrutinee vs literal patterns (wildcards = catch-all) |
| Names | Local scope hit → `Load`; otherwise `DeclRef` (Sema resolves) |
| Types | Symbolic `TypeName`/`PtrType`/… — resolved by Sema |

### 6.3 Emission helpers

```cpp
Ref emit(Op op, std::uint32_t a = 0, std::uint32_t b = 0, NodeIndex src = NONE);
Ref emitBlock(std::vector<Ref> members, NodeIndex src = NONE);
Ref emitLoop (std::vector<Ref> members, NodeIndex src = NONE);
Ref emitInvalid(NodeIndex src = NONE);
```

`emit` writes one entry to each of `op`, `data`, `src` — guaranteeing the 13-byte invariant.

### 6.4 Depth limit

`DepthGuard` in AstGen raises `Invalid` past `MAX_DEPTH = 512` — no stack overflow on adversarial input.

---

## 7. Pipeline and Caching

### 7.1 Stages

| Stage | Unit | Reads | Produces | Cached |
|---|---|---|---|---|
| Parse | File | Source | AST | No (rebuilt) |
| AstGen | File | AST | CIR | Yes |
| Sema | Module | CIR, dependency interfaces | AIR, interface | Yes |
| Codegen | Module | AIR | Object | Yes |
| Link | Program | Objects | Executable | Yes |
| Test | Test program | Executable | Results | No (until env tracking) |

- **File**: the unit of lowering.
- **Module**: a file, or a small set of files that import each other in a cycle (SCC). Unit of Sema and codegen.
- **Package**: a directory with `cora.mod`. Unit of versioning.

### 7.2 Cache keys

```
H(x)          = BLAKE3-256 over length-prefixed fields x

cirKey        = H("cir",  compiler, dialect, H(semantic_source))
semaKey       = H("sema", compiler, cirKey_of_each_file_in_module,
                  target, defines, interface_of_each_imported_module)
objKey        = H("obj",  compiler, H(AIR_of_module), codegen_flags,
                  backend_identity)
linkKey       = H("link", object_digests, link_flags, linker_identity)

interface(M)  = H( exported signatures and every type they reach,
                   generic / comptime / inline bodies,
                   interfaces of modules whose types appear in them )
```

`semantic_source` = source bytes with comments, doc comments, and whitespace excised. A comment edit produces the same `cirKey`.

### 7.3 Action execution loop

```cpp
Result execute(Engine& e, const Action& a) {
    Digest key = e.keyOf(a);              // inputs only
    if (auto hit = e.cache.lookup(key))   // verified on load
        return e.replay(*hit);            // outputs AND warnings
    Result r = e.run(a);                  // no global state
    if (r.ok) e.cache.store(key, r);
    return r;
}
```

- **Warnings are stored with the result.** A cache hit replays them — otherwise the second build would be silent.
- **Failures are not stored.** A failed action re-runs next time.
- **No global state.** Actions are pure functions of their inputs.

### 7.4 Cache layers

| Layer | Location | Contents |
|---|---|---|
| Local | `<project>/.cora-cache/` | CIR, AIR, objects for this project |
| Global | `~/.cache/cora/` (or platform) | CIR for downloaded packages (immutable) |

- **Write through** to both layers.
- **Promote by hard link**, never copy.
- **No `fsync` for cache entries.** A lost entry is a miss, not corruption; digest check catches partial writes.
- **Evict by age and total size**, never by validity. Timestamps decide what to evict; they never decide what is correct.

### 7.5 Manifest layout

Per-SCC manifest files, not one monolith:

```
.cora/build/<config-hash>/
    manifest/<scc-hash>.json
    index.sqlite                      (optional; rebuildable)
.cora-cache/
    <aa>/<bbbb…>                      (BLAKE3 hex → bytes)
```

Each SCC's manifest is written atomically (temp file + rename). Parallel `cora build` invocations are safe: they read per-SCC files (immutable once written, keyed by content) and each writes its own.

---

## 8. Incremental Compilation

### 8.1 What each change triggers

| Change in dependency | Redone in dep | Redone in dependent | Relink |
|---|---|---|---|
| Timestamp only | — | — | — |
| Comment / whitespace | — (semantic hash unchanged) | — | — |
| Opaque function body | CIR, Sema, object | — | Yes |
| `Transparent` (inline/generic) body | CIR, Sema, object | Sema, object if AIR changed | Yes |
| Exported signature | CIR, Sema, object | Sema, object if AIR changed | Yes |
| Different target | Sema, object | Sema, object | Yes |
| New compiler build | Everything | Everything | Yes |

### 8.2 `Opaque` vs `Transparent` body visibility

Every item is classified as `Opaque` (default) or `Transparent`:

- **`Opaque`**: only signature cross-module visible. No inlining, no const-eval, no monomorphization from another module. **The common case.**
- **`Transparent`**: body is part of `iface_hash`. Required for:
  - `inline`-annotated functions
  - Generic definitions
  - `comptime` / `const` items
  - Operator implementations

`interface(M)` includes every `Transparent` body. This is what makes incrementality **sound**: a body change in a `Transparent` item correctly re-Semas dependents.

### 8.3 No mtime/inode hints

**Hash every source on every run.** 500 files × 4 KiB takes 1.9 ms — faster than any hint mechanism, and deterministic.

---

## 9. Parallelism

### 9.1 Front end is embarrassingly parallel

```cpp
void Engine::front(Path path) {
    Module m = execute(frontAction(path));    // cache hit, or parse + AstGen
    for (const Import& i : m.imports)
        if (auto dep = resolve(i, path); dep && seen.insert(*dep))
            jobs.submit([=, this] { front(*dep); });
}
```

- **No synchronization** between file jobs. The CAS is the only shared state, and `put` is atomic (temp + rename).
- **No global interner.** Strings are per-file/per-chunk.
- **No dependency resolution** during front end. Imports are recorded, not followed.

### 9.2 Typed stages

- Group import cycles into modules (Tarjan) after file jobs finish.
- A module's Sema starts when its dependencies' interfaces exist.
- Codegen for a module runs while dependents are being checked.
- `-j N` bounds everything via the shared thread pool.

### 9.3 Parallelism tiers

| Tier | Stage | Per-unit |
|---|---|---|
| 1 (coarse) | Files | Lex, parse, AstGen, syntactic vet, check |
| 2 (medium) | SCCs | Sema, codegen, link |
| 3 (fine) | Functions | AIR lowering, object emission |

### 9.4 Per-thread LLVM contexts

LLVM is **not thread-safe** for a shared context. Use one `LLVMContext` per thread, split into per-SCC modules, merge at link.

### 9.5 Tests that must hold

- `-j1` and `-j16` give identical digests and diagnostics.
- A second build is all hits.
- A loaded module equals a freshly built one.
- A corrupted object is rebuilt.

---

## 10. Built-in Tools

### 10.1 `cora fmt`

- Walks the AST with a `Renderer`.
- Emits any `.Comment`/`.DocComment` tokens between `emitted_token` and the node's `firstToken` — at current indent, on own line — unless the comment's start byte is on the same source line as the previous emitted token (then inline).
- **Trailing-comma rule:** if `tokens[lastToken(list) - 1].tag == Comma`, emit the list multiline regardless of width.
- **Emits all token text verbatim** via `tokenSlice` — never reconstruct literals.
- `--check` exits 1 if any file would change.

**Idempotency test:** `for each .cora file: fmt(fmt(x)) == fmt(x)`. Any failure is a formatter bug.

### 10.2 `cora vet`

Runs on **AST** (never CIR or AIR), with optional `TypeFacts` side table.

**Syntactic checks (AST only):**
- `unused_import`, `unused_variable`, `shadowed_variable`
- `empty_block`, `unreachable_code`, `duplicate_field`
- `unreachable_match_arm`, `defer_in_loop`
- `todo_comment`, `deprecated_syntax`, `long_line`

**Typed checks (need `TypeFacts`):**
- `unused_result`, `implicit_discard`
- `invalid_format_string`, `error_not_handled`
- `wrong_arg_count`, `private_access`

**Cache key:** `K_vet_file = BLAKE3(semantic_source, dep_iface_hashes, vet_version, check_set)`. No CIR dependency — vet runs **before** Sema in the pipeline, in parallel across files.

### 10.3 `cora doc`

- Walks the AST for `pub` declarations.
- For each, finds the `DocComment` tokens immediately preceding `main_token`.
- Renders signatures by walking the AST node — **no Sema required**.
- Cross-links resolve doc comments like `[`TypeName`]` to type pages.

### 10.4 `cora test`

Go-model test runner:

- **Discovery:** `*_test.cora` files. Internal (`package foo`) vs external (`package foo_test`).
- **`@test` attribute** on functions; discovered during Sema.
- **Synthesized `__test_main()`** per test package, linked from cached objects.
- **Subtests:** `t.Run(name, fn)` and `t.Parallel()`.
- **Result caching:** `K_test = BLAKE3(test_binary_hash, argv, filtered_env, cwd)`. `--count=1` forces re-run.
- **Coverage:** `--config=coverage` changes `ConfigHash` → separate cache universe.
- **Filtering:** `--run <regex>`, `--bench <regex>`, `--shard i/n`.

### 10.5 `cora run`

- Uses a **CIR interpreter** (fast dev loop).
- No linking, no object files.
- `cora run --release` = full native build + exec, for benchmarks.

### 10.6 `cora check`

- Runs CIR + Sema, no codegen. The fast edit loop.

### 10.7 `cora cache` and `cora mod`

- `cora cache stats | gc | clean`: manage CAS.
- `cora mod init | add | tidy | why | verify | vendor`: manage packages.

---

## 11. Build System and Package Manager

### 11.1 Manifest

```toml
[package]
name    = "myapp"
version = "0.1.0"
cora    = "0.2"

[dependencies]
"cora-std" = { url = "https://github.com/djoezeke/cora-std",
               hash = "blake3:abc123…" }
"json"     = { path = "../json" }

[build]
target   = "x86_64-unknown-linux-gnu"
optimize = "debug"
```

**Content pinning only.** URL + BLAKE3 hash. No version constraints, no tag, no solver. A tag is resolved at `cora get` time to a hash and pinned.

### 11.2 `cora.sum`

Records the BLAKE3 hash of each version's file tree. A mismatch stops the build. The manifest + sum are the lock.

### 11.3 Project layout

```
hello/
  cora.mod            manifest
  cora.sum            dependency hashes
  src/main.cora       program "hello"
  src/lib.cora        what other packages import
  src/cmd/gen.cora    a second program, "gen"
  tests/              tests that see only exports
  cora-out/           build outputs
```

### 11.4 Version selection

Content pinning. No MVS. Transitive deps are pinned by each package's manifest. Diamond conflicts are the user's problem — a clear error: "package `foo` required at hash `X` and `Y`".

### 11.5 No build scripts

**Disallowed in v1.** A declarative `cora.mod` only. If arbitrary code execution is ever needed, it is a separate, sandboxed feature added after `cora run` works.

---

## 12. Implementation Phases

Each phase is a task for an agent. Phase N+1 does not start until phase N's acceptance tests pass.

| Phase | Deliverable | Acceptance |
|---|---|---|
| **0 — Bootstrap** | CMake project, BLAKE3 vendored, CI, `cora --version` | Clean build, tests pass, CI green |
| **1 — Lexer** | `TokenStream` (5 B/token) + lexer | 100+ token tests; `sizeof` per token = 5 |
| **2 — Parser + AST** | `Ast` (13 B/node), error recovery | Every `NodeTag` tested; post-order invariant; broken inputs never crash |
| **3 — `cora fmt`** | AST walker → canonical output | Idempotency test passes; comment preservation; `--check` exit codes |
| **4 — `cora vet`** | Syntactic checks on AST | ≥ 3 positive + ≥ 3 negative per check |
| **5 — `cora check`** | Name resolution + `TypeFacts` | 20 typed golden cases |
| **6 — CIR + Sema** | `lowerToCir(Ast) → Module` | Round-trip serialization; type identity content-hashed |
| **7 — `cora run`** | CIR interpreter | 30+ e2e programs match expected output |
| **8 — Multi-file** | Import graph, SCC graph, CAS | Cyclic imports work; cache hit < 100 ms |
| **9 — Per-fn cache + AIR** | Per-function AIR, per-function keys | One-function edit invalidates one AIR entry |
| **10 — LLVM backend** | Native codegen | Hello world; per-function object reuse; `--reproducible` check |
| **11 — Parallelism** | Work-stealing pool | 1000-file project < 1/3 serial time; TSan clean |
| **12 — `cora test`** | Go-model runner | Internal+external; subtests; result cache |
| **13 — `cora doc`** | AST → HTML/Markdown | Doc comments, signatures, cross-links |
| **14 — Package manager** | `cora.mod`, `cora.sum`, `cora get` | Multi-package project; diamond-dep error |
| **15 — `cora-analyzer`** | LSP binary | Hover, goto-def; edits invalidate one file |

### Milestone summary

| Milestone | Phases | Shippable artifact |
|---|---|---|
| **M1: Tooling core** | 0–4 | `cora fmt`, `cora vet` (syntactic) |
| **M2: Interpreter** | 5–7 | `cora check`, `cora run` (single-file) |
| **M3: Multi-file** | 8 | `cora build`/`cora run` across files |
| **M4: Incrementality** | 9, 11 | Fast rebuilds, parallel modules |
| **M5: Native code** | 10 | `cora build` produces native binaries |
| **M6: Full toolchain** | 12–13 | `cora test`, `cora doc` |
| **M7: Distribution** | 14 | `cora get`, multi-package projects |
| **M8: IDE** | 15 | `cora-analyzer` LSP |

---

## 13. Comparison with Zig

### 13.1 Memory

| Aspect | Zig | Cora |
|---|---|---|
| Token size | 5 B | 5 B |
| AST node size | 13 B base, ~15.6 B avg | 13 B base, ~14–16 B avg |
| CIR/ZIR instruction | 9 B (ZIR) | 13 B (adds `src` column) |
| Per-file AST (88 kLOC) | ~4.1 MB | ~4.2 MB (+trivia) |
| Per-file CIR (248k inst) | ~2.2 MB | ~3.2 MB |

**Cora's CIR is deliberately 44% larger** to carry a self-contained `src` column, so diagnostics work without the AST. AST sizes are identical.

### 13.2 Performance

| Aspect | Zig | Cora |
|---|---|---|
| Front-end parallelism | Per-file ZIR; coarser Sema coupling | Per-file, no shared interner, fully independent jobs |
| Incremental correctness | Work-in-progress; over-analysis bugs persist | Designed in from day one; cached warnings, `Transparent` bodies in `iface_hash` |
| Incremental granularity | Per-file ZIR; declaration-level correlation | Per-declaration chunks; byte-identical reuse |
| Cold-build throughput | Mature lexer/parser (~8.9M lines/s stage throughput) | No measured numbers yet; C backend will be slower for codegen |
| Cache locality | SoA hot columns | SoA hot columns; chunked for finer reuse |

**Verdict:** Zig wins on cold-build maturity and instruction density (9 B vs 13 B). Cora's design wins on incremental correctness and front-end parallel granularity.

### 13.3 AST node comparison

| Aspect | Zig | Cora |
|---|---|---|
| Node size | 13 B | 13 B |
| Column split | SoA (3 columns) | SoA (3 columns) |
| `main_token` only | Yes | Yes |
| No first/last tables | Yes (derived) | Yes (derived) |
| No flag bits | Yes (from tokens) | Yes (from tokens) |
| Variable payload | `extra_data` `{start, end}` | `extra_data` `{start, len}` |
| Post-order | Yes | Yes |
| `NONE` sentinel | `0xFFFFFFFF` | `0xFFFFFFFF` |
| Trivia table | None (re-scan) | Yes (+2% memory for fmt/doc speed) |
| Typed views | Per-tag methods | `.def`-generated structs |

**Cora matches Zig's AST byte-for-byte.** The only differences are a trivia table (+2% memory) and typed views (ergonomics). The interesting departures are one layer up (CIR's `src` column) and one layer down (arena allocation).

---

## 14. Invariants to Test Forever

| # | Invariant | Verification |
|---|---|---|
| 1 | `sizeof(TokenTag) == 1`, `starts` per token = 4 B | `static_assert` in `token.h` |
| 2 | `sizeof(NodeData) == 8`, `alignof(NodeData) == 4` | `static_assert` in `node_data.h` |
| 3 | Per-node bytes = 13 | Unit test |
| 4 | Per-instruction bytes = 13 | Unit test |
| 5 | Children before parents (post-order) | Parser test |
| 6 | `firstToken(n) <= lastToken(n)` for all `n` | Round-trip test |
| 7 | Every `Ref` in a chunk < that chunk's `op.size()` | Chunk verifier |
| 8 | Chunk bytes unaffected by edits to other chunks | Incremental test |
| 9 | Same source → byte-identical AST + CIR | Determinism test, any path, any thread count |
| 10 | `fmt(fmt(x)) == fmt(x)` | Idempotency test, whole corpus |
| 11 | Comment tokens survive every tool | Formatter / doc test |
| 12 | Corrupt blob rejected on load | Fuzzing test |
| 13 | No UB from `NodeData` union access | All access via tag-matching member; raw access via `memcpy` |
| 14 | `-j1` and `-j16` give identical digests and diagnostics | CI test |
| 15 | Second build is all hits | Benchmark test |

If any of these fails, a data structure has grown a hidden dependency on allocation order, thread identity, or file path — and the cache will silently return the wrong bytes.

---

*This document is the design of record. Amend it only by explicit PR with a corresponding `PROGRESS.md` note.*