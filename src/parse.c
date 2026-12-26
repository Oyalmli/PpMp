/* Source text to operations. */
#include "program.h"

#include <string.h>

const OpInfo op_info[OP_KINDS] = {
    [OP_PUSH]      = {0,   0, 1, "- -> a",           "Push a number or a text"},

    [OP_ADD]       = {'+', 2, 1, "a b -> a+b",       "Add"},
    [OP_SUB]       = {'-', 2, 1, "a b -> a-b",       "Subtract"},
    [OP_MUL]       = {'*', 2, 1, "a b -> a*b",       "Multiply"},
    [OP_DIV]       = {'/', 2, 1, "a b -> a/b",       "Divide, rounding down"},
    [OP_MOD]       = {'%', 2, 1, "a b -> a mod b",   "Remainder, with the same sign as b"},
    [OP_NEG]       = {'_', 1, 1, "a -> -a",          "Flip the sign"},
    [OP_AND]       = {'&', 2, 1, "a b -> a and b",   "1 in every bit where both a and b have one"},
    [OP_OR]        = {'|', 2, 1, "a b -> a or b",    "1 in every bit where a or b has one, or both"},
    [OP_XOR]       = {'~', 2, 1, "a b -> a xor b",   "1 in every bit where a and b differ"},
    [OP_EQ]        = {'=', 2, 1, "a b -> f",         "1 if a equals b, else 0"},
    [OP_LT]        = {'<', 2, 1, "a b -> f",         "1 if a is less than b, else 0"},
    [OP_GT]        = {'>', 2, 1, "a b -> f",         "1 if a is greater than b, else 0"},
    [OP_NOT]       = {'!', 1, 1, "a -> f",           "1 if a is 0, else 0"},
    [OP_RAND]      = {'u', 1, 1, "n -> r",           "Random whole number from 0 to n-1, each equally likely"},

    [OP_DUP]       = {':', 0, 1, "a -> a a",         "Duplicate the top"},
    [OP_DROP]      = {'$', 1, 0, "a -> -",           "Drop the top"},
    [OP_SWAP]      = {'z', 2, 2, "a b -> b a",       "Swap the top two"},
    [OP_OVER]      = {'o', 0, 1, "a b -> a b a",     "Copy the second value to the top"},
    [OP_ROT]       = {'r', 3, 3, "a b c -> b c a",   "Bring the third value to the top"},

    [OP_GET]       = {'g', 0, 1, "- -> cell",        "Push the cell"},
    [OP_SET]       = {'s', 1, 0, "a -> -",           "Store a in the cell"},
    [OP_CLEAR]     = {'x', 1, 0, "n -> -",           "Clear n cells from MP upwards, setting them to 0"},
    [OP_WHERE]     = {'m', 0, 1, "- -> MP",          "Push the position of MP"},
    [OP_GOTO]      = {'t', 1, 0, "n -> -",           "Move MP to cell n"},
    [OP_UP]        = {'^', 0, 0, "-",                "Move MP up one cell"},
    [OP_DOWN]      = {'v', 0, 0, "-",                "Move MP down one cell"},
    [OP_MOVE]      = {'j', 1, 0, "n -> -",           "Move MP by n cells, where a negative n moves it down"},
    [OP_MOVE_CELL] = {'J', 0, 0, "-",                "Move MP by the number in the cell, leaving the cell unchanged"},

    [OP_MAP_GET]   = {'G', 1, 1, "k -> a",           "Push what the map has for the key k, or 0 if it has nothing"},
    [OP_MAP_SET]   = {'S', 2, 0, "a k -> -",         "Store a in the map for the key k. 0 takes k out of the map"},
    [OP_MAP_ADD]   = {'A', 2, 1, "n k -> a",         "Add n to what the map has for the key k, and push the sum"},

    [OP_MAIN_GET]  = {'R', 1, 1, "n -> a",           "Push cell n of the main tape, which all threads share"},
    [OP_MAIN_SET]  = {'K', 2, 0, "a n -> -",         "Store a in cell n of the main tape"},
    [OP_MAIN_ADD]  = {'D', 2, 0, "a n -> -",         "Add a to cell n of the main tape. No other thread can come in between"},

    [OP_BLOCK]     = {'{', 0, 1, "- -> p",           "Push a pointer to this block, then skip past its }"},
    [OP_RETURN]    = {'}', 0, 0, "-",                "Return from the block"},
    [OP_CALL]      = {'@', 1, 0, "p -> -",           "Call the block p"},
    [OP_IF]        = {'?', 2, 0, "f p -> -",         "If: call the block p if f is not 0"},
    [OP_IF_ELSE]   = {';', 3, 0, "f p q -> -",       "If-else: call the block p if f is not 0, otherwise the block q"},
    [OP_LOOP]      = {'[', 0, 0, "-",                "Start of a stack loop"},
    [OP_LOOP_END]  = {']', 1, 0, "f -> -",           "Go back to the matching [ if f is not 0"},
    [OP_MLOOP]     = {'(', 0, 0, "-",                "Start of a memory loop"},
    [OP_MLOOP_END] = {')', 0, 0, "-",                "Go back to the matching ( if the cell is not 0"},

    [OP_JOIN]      = {',', 2, 1, "t u -> tu",        "Join two texts, with u after t"},
    [OP_LENGTH]    = {'l', 1, 1, "t -> n",           "Length of t in bytes"},
    [OP_TO_INT]    = {'i', 1, 2, "t -> n ok",        "Read t as a whole number. ok is 1 if it was one, else 0"},
    [OP_SPLIT]     = {'k', 2, 2, "t c -> rest first", "Split t at the first byte c"},
    [OP_CUT]       = {'h', 2, 2, "t n -> rest first", "Cut t after its first n bytes"},
    [OP_FIRST]     = {'b', 1, 2, "t -> rest c",      "Split off the first byte c"},
    [OP_PREPEND]   = {'a', 2, 1, "rest c -> t",      "Put the byte c in front of rest"},

    [OP_WRITE]       = {'w', 1, 0, "t -> -",         "Write t as text"},
    [OP_WRITE_CELL]  = {'W', 0, 0, "-",              "Write the cell as text"},
    [OP_PRINT]       = {'p', 1, 0, "a -> -",         "Write a as a decimal number"},
    [OP_PRINT_CELL]  = {'P', 0, 0, "-",              "Write the cell as a decimal number"},
    [OP_FIXED]       = {'f', 2, 0, "a d -> -",       "Write a with a decimal point before its last d digits"},
    [OP_LINE]        = {'c', 0, 1, "- -> t",         "Read a line as text"},
    [OP_LINE_CELL]   = {'C', 0, 0, "-",              "Read a line as text into the cell"},
    [OP_NUMBER]      = {'n', 0, 1, "- -> a",         "Read a number"},
    [OP_NUMBER_CELL] = {'N', 0, 0, "-",              "Read a number into the cell"},
    [OP_SYSTEM]      = {'I', 1, 1, "... f -> r",     "Call the function f of the operating system, as in \"close n\"I"},

    [OP_THREADS]   = {'T', 2, 0, "n p -> -",         "Run the block p in n threads, and wait for all of them. Each has its number from 0 to n-1 on a stack of its own, and a tape and a map of its own"},
};

/* ------------------------------------------------------------------ */

typedef struct Parser {
    Program *p;
    const char *src;
    size_t len, i;
    uint32_t line, col;
    uint32_t *open; /* indexes of brackets not closed yet */
    size_t nopen, open_cap;
    Diag *err;
    const Function *known; /* functions of the programs before it */
    uint32_t nknown;
} Parser;

static void msg_str(Diag *d, const char *s) {
    size_t n = strlen(d->msg), k = strlen(s);
    if (k > sizeof d->msg - 1 - n) k = sizeof d->msg - 1 - n;
    memcpy(d->msg + n, s, k);
    d->msg[n + k] = 0;
}

static void msg_num(Diag *d, uint32_t v) {
    char tmp[12];
    int n = 0;
    do tmp[n++] = (char)('0' + v % 10); while (v /= 10);
    char out[12];
    for (int k = 0; k < n; k++) out[k] = tmp[n - 1 - k];
    out[n] = 0;
    msg_str(d, out);
}

static bool fail(Parser *ps, uint32_t line, uint32_t col) {
    ps->err->line = line;
    ps->err->col = col;
    return false;
}

/* Moves past one byte, keeping line and column up to date. Columns count
 * characters, so the bytes that continue a UTF-8 character do not count. */
static void advance(Parser *ps) {
    unsigned char c = (unsigned char)ps->src[ps->i++];
    if (c == '\n') {
        ps->line++;
        ps->col = 1;
    } else if ((c & 0xc0) != 0x80) {
        ps->col++;
    }
}

static void *grow(void *p, uint32_t *cap, size_t item) {
    uint32_t n = *cap ? *cap * 2 : 64;
    p = ppmp_realloc(p, *cap * item, n * item);
    *cap = n;
    return p;
}

static Op *add_op(Parser *ps, OpKind kind, uint32_t line, uint32_t col,
                  size_t start) {
    Program *p = ps->p;
    if (p->nops == p->ops_cap) p->ops = grow(p->ops, &p->ops_cap, sizeof *p->ops);
    Op *op = &p->ops[p->nops++];
    op->kind = (uint8_t)kind;
    op->arg = 0;
    op->line = line;
    op->col = col;
    op->start = (uint32_t)start;
    op->len = (uint32_t)(ps->i - start);
    return op;
}

static void add_literal(Parser *ps, Val v, uint32_t line, uint32_t col,
                        size_t start) {
    Program *p = ps->p;
    if (p->nlits == p->lits_cap) p->lits = grow(p->lits, &p->lits_cap, sizeof *p->lits);
    p->lits[p->nlits] = v;
    add_op(ps, OP_PUSH, line, col, start)->arg = p->nlits++;
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int digit_at(const Parser *ps, size_t i) { return i < ps->len ? hex_value(ps->src[i]) : -1; }

/* How many bits each digit has in the number at ps->i: 4 after 0x, 3 after 0o and
 * 1 after 0b. 0 if it is a decimal one. 0x, 0o and 0b without a digit after them are
 * a 0 and an operation, as in `0o+`. */
static int digit_bits(const Parser *ps) {
    if (ps->src[ps->i] != '0' || ps->i + 2 >= ps->len) return 0;
    int d = digit_at(ps, ps->i + 2);
    switch (ps->src[ps->i + 1]) {
    case 'x': return d >= 0 ? 4 : 0;
    case 'o': return d >= 0 && d <= 9 ? 3 : 0;
    case 'b': return d >= 0 && d <= 9 ? 1 : 0;
    default: return 0;
    }
}

/* Reads a number in hexadecimal, octal or binary, where each digit has so many bits. */
static bool parse_bits(Parser *ps, int bits) {
    uint32_t line = ps->line, col = ps->col;
    size_t start = ps->i;
    advance(ps);
    advance(ps);
    size_t first = ps->i;
    while (digit_at(ps, ps->i) >= 0 && digit_at(ps, ps->i) < 1 << bits) advance(ps);
    /* `0b12` is a mistake, and not the numbers 1 and 2. */
    if (bits < 4 && digit_at(ps, ps->i) >= 0 && digit_at(ps, ps->i) <= 9) {
        char shown[4] = {'\'', ps->src[ps->i], '\'', 0};
        msg_str(ps->err, shown);
        msg_str(ps->err, bits == 3 ? " is not an octal digit" : " is not a binary digit");
        return fail(ps, ps->line, ps->col);
    }
    /* Its bytes from the lowest up are what a text with this number has. */
    size_t size = (ps->i - first) * (size_t)bits / 8 + 2;
    uint8_t *bytes = ppmp_alloc(size);
    memset(bytes, 0, size);
    size_t at = 0;
    for (size_t i = ps->i; i-- > first; at += (size_t)bits) {
        unsigned d = (unsigned)hex_value(ps->src[i]) << at % 8;
        bytes[at / 8] |= (uint8_t)d;
        bytes[at / 8 + 1] |= (uint8_t)(d >> 8);
    }
    add_literal(ps, val_from_bytes(bytes, size), line, col, start);
    ppmp_free(bytes, size);
    return true;
}

/* Reads a text. ps->i is at the opening quote. */
static bool parse_text(Parser *ps) {
    uint32_t line = ps->line, col = ps->col;
    size_t start = ps->i;
    PpmpBuf bytes = {0};
    advance(ps);
    for (;;) {
        if (ps->i >= ps->len) {
            ppmp_buf_free(&bytes);
            msg_str(ps->err, "text without a closing quote");
            ps->err->unfinished = true;
            return fail(ps, line, col);
        }
        char c = ps->src[ps->i];
        if (c == '"') {
            advance(ps);
            break;
        }
        if (c != '\\') {
            ppmp_buf_add(&bytes, &c, 1);
            advance(ps);
            continue;
        }
        uint32_t eline = ps->line, ecol = ps->col;
        advance(ps);
        char e = ps->i < ps->len ? ps->src[ps->i] : 0;
        char byte;
        switch (e) {
        case 'n': byte = '\n'; break;
        case 't': byte = '\t'; break;
        case 'r': byte = '\r'; break;
        case '0': byte = 0; break;
        case '\\': byte = '\\'; break;
        case '"': byte = '"'; break;
        case 'x': {
            int hi = ps->i + 1 < ps->len ? hex_value(ps->src[ps->i + 1]) : -1;
            int lo = ps->i + 2 < ps->len ? hex_value(ps->src[ps->i + 2]) : -1;
            if (hi < 0 || lo < 0) {
                ppmp_buf_free(&bytes);
                msg_str(ps->err, "\\x needs two hexadecimal digits");
                return fail(ps, eline, ecol);
            }
            byte = (char)(hi * 16 + lo);
            advance(ps);
            advance(ps);
            break;
        }
        default: {
            ppmp_buf_free(&bytes);
            if (ps->i >= ps->len) {
                msg_str(ps->err, "text without a closing quote");
                ps->err->unfinished = true;
                return fail(ps, line, col);
            }
            /* Show the whole character after the backslash. */
            char shown[8] = {e};
            size_t n = 1;
            while (n < 4 && ps->i + n < ps->len &&
                   ((unsigned char)ps->src[ps->i + n] & 0xc0) == 0x80) {
                shown[n] = ps->src[ps->i + n];
                n++;
            }
            if ((unsigned char)e < 0x20) shown[0] = 0;
            msg_str(ps->err, "unknown escape \\");
            msg_str(ps->err, shown);
            return fail(ps, eline, ecol);
        }
        }
        advance(ps);
        ppmp_buf_add(&bytes, &byte, 1);
    }
    add_literal(ps, val_from_bytes(bytes.p, bytes.len), line, col, start);
    ppmp_buf_free(&bytes);
    return true;
}

static bool is_opener(uint8_t kind) {
    return kind == OP_BLOCK || kind == OP_LOOP || kind == OP_MLOOP;
}

static bool is_closer(uint8_t kind) {
    return kind == OP_RETURN || kind == OP_LOOP_END || kind == OP_MLOOP_END;
}

static void msg_quoted(Diag *d, uint8_t kind) {
    char s[4] = {'\'', op_info[kind].ch, '\'', 0};
    msg_str(d, s);
}

static bool close_bracket(Parser *ps, uint32_t index) {
    Program *p = ps->p;
    Op *closer = &p->ops[index];
    if (ps->nopen == 0) {
        msg_quoted(ps->err, closer->kind);
        msg_str(ps->err, " has no matching opening bracket");
        return fail(ps, closer->line, closer->col);
    }
    uint32_t open_index = ps->open[ps->nopen - 1];
    Op *opener = &p->ops[open_index];
    /* Each closer is the kind right after its opener. */
    if (closer->kind != opener->kind + 1) {
        msg_quoted(ps->err, closer->kind);
        msg_str(ps->err, " cannot close the ");
        msg_quoted(ps->err, opener->kind);
        msg_str(ps->err, " at ");
        msg_num(ps->err, opener->line);
        msg_str(ps->err, ":");
        msg_num(ps->err, opener->col);
        return fail(ps, closer->line, closer->col);
    }
    ps->nopen--;
    if (closer->kind == OP_RETURN) {
        closer->arg = opener->arg;
        p->blocks[opener->arg - 1].close = index;
    } else {
        closer->arg = open_index;
        opener->arg = index;
    }
    return true;
}

static void open_bracket(Parser *ps, uint32_t index) {
    Program *p = ps->p;
    if (ps->nopen == ps->open_cap) {
        size_t cap = ps->open_cap ? ps->open_cap * 2 : 32;
        ps->open = ppmp_realloc(ps->open, ps->open_cap * sizeof *ps->open,
                                cap * sizeof *ps->open);
        ps->open_cap = cap;
    }
    ps->open[ps->nopen++] = index;
    if (p->ops[index].kind == OP_BLOCK) {
        if (p->nblocks == p->blocks_cap)
            p->blocks = grow(p->blocks, &p->blocks_cap, sizeof *p->blocks);
        p->blocks[p->nblocks].open = index;
        p->blocks[p->nblocks].close = 0;
        p->ops[index].arg = ++p->nblocks;
    }
}

/* The operation at `index` is an `I`. The text right before it says how many values it
 * takes and leaves, so that has to be known here. */
static bool parse_system(Parser *ps, uint32_t index) {
    Program *p = ps->p;
    Op *op = &p->ops[index], *text = index ? op - 1 : op;
    const Val v = text->kind == OP_PUSH ? p->lits[text->arg] : VAL_ZERO;
    uint8_t s[PPMP_SYSTEM_TEXT];
    size_t n = val_text_len(v);
    PpmpSystem f;
    if (n > sizeof s) {
        msg_str(ps->err, "the text before I is too long");
        return fail(ps, text->line, text->col);
    }
    val_text_copy(v, s, 0, n);
    const char *wrong = ppmp_system_parse(&f, s, n);
    if (wrong) {
        msg_str(ps->err, wrong);
        return fail(ps, text->line, text->col);
    }
    op->arg = (f.count + 1u) | (f.rooms + 1u) << 8;
    return true;
}

/* The operation at `index` is a `T`. Its block stands right before it, so that it is
 * known which blocks run in threads. */
static bool parse_threads(Parser *ps, uint32_t index) {
    const Program *p = ps->p;
    Op *op = &p->ops[index];
    if (!index || op[-1].kind != OP_RETURN) {
        msg_str(ps->err, "T needs a block right before it, as in 100{...}T");
        return fail(ps, op->line, op->col);
    }
    op->arg = op[-1].arg;
    return true;
}

static bool in_name(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* The last one with this name, or NULL. */
static const Function *find_name(const Function *names, uint32_t n, const char *text, uint32_t len) {
    while (n--)
        if (names[n].len == len && !memcmp(names[n].text, text, len)) return &names[n];
    return NULL;
}

static bool fail_name(Parser *ps, const char *before, const char *text, uint32_t len, const char *after,
                      uint32_t line, uint32_t col) {
    char shown[48] = {0};
    memcpy(shown, text, len < sizeof shown ? len : sizeof shown - 1);
    msg_str(ps->err, before);
    msg_str(ps->err, "'");
    msg_str(ps->err, shown);
    msg_str(ps->err, after);
    return fail(ps, line, col);
}

/* A `'` with a name: a function if a { follows at once, and otherwise a call of one. */
static bool parse_name(Parser *ps) {
    Program *p = ps->p;
    const uint32_t line = ps->line, col = ps->col;
    const size_t start = ps->i;
    advance(ps);
    if (ps->i == ps->len || !in_name(ps->src[ps->i]) || (ps->src[ps->i] >= '0' && ps->src[ps->i] <= '9')) {
        msg_str(ps->err, "' needs the name of a function after it");
        return fail(ps, line, col);
    }
    while (ps->i < ps->len && in_name(ps->src[ps->i])) advance(ps);
    const Function name = {ps->src + start + 1, (uint32_t)(ps->i - start - 1), p->nblocks + 1, line, col};
    if (ps->i == ps->len || ps->src[ps->i] != '{') {
        if (p->nuses == p->uses_cap) p->uses = grow(p->uses, &p->uses_cap, sizeof *p->uses);
        p->uses[p->nuses++] = p->nops;
        add_literal(ps, VAL_ZERO, line, col, start);
        add_op(ps, OP_CALL, line, col, start);
        return true;
    }
    const Function *was = find_name(p->names, p->nnames, name.text, name.len);
    if (was) {
        fail_name(ps, "", name.text, name.len, " is already defined at ", line, col);
        msg_num(ps->err, was->line);
        msg_str(ps->err, ":");
        msg_num(ps->err, was->col);
        return false;
    }
    if (find_name(ps->known, ps->nknown, name.text, name.len))
        return fail_name(ps, "", name.text, name.len, " is already defined", line, col);
    advance(ps);
    if (p->nnames == p->names_cap) p->names = grow(p->names, &p->names_cap, sizeof *p->names);
    p->names[p->nnames++] = name;
    add_op(ps, OP_BLOCK, line, col, start);
    open_bracket(ps, p->nops - 1);
    return true;
}

/* Now that all functions are known, their calls get the numbers of the blocks. */
static bool find_functions(Parser *ps) {
    Program *p = ps->p;
    uint32_t own = 0;
    for (uint32_t i = 0; i < p->nuses; i++) {
        const Op *op = &p->ops[p->uses[i]];
        const char *text = p->src + op->start + 1;
        const Function *name = find_name(p->names, p->nnames, text, op->len - 1);
        if (name) p->uses[own++] = p->uses[i];
        else name = find_name(ps->known, ps->nknown, text, op->len - 1);
        if (!name) return fail_name(ps, "there is no function ", text, op->len - 1, "", op->line, op->col);
        p->lits[op->arg] = val_from_i64(name->block);
    }
    p->nuses = own;
    return true;
}

static bool parse_all(Parser *ps) {
    static uint8_t kind_of[256];
    if (!kind_of['+'])
        for (int k = 0; k < OP_KINDS; k++)
            if (op_info[k].ch) kind_of[(unsigned char)op_info[k].ch] = (uint8_t)k;

    while (ps->i < ps->len) {
        unsigned char c = (unsigned char)ps->src[ps->i];
        uint32_t line = ps->line, col = ps->col;
        size_t start = ps->i;

        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            advance(ps);
        } else if (c == '#') {
            while (ps->i < ps->len && ps->src[ps->i] != '\n') advance(ps);
        } else if (digit_bits(ps)) {
            if (!parse_bits(ps, digit_bits(ps))) return false;
        } else if (c >= '0' && c <= '9') {
            while (ps->i < ps->len && ps->src[ps->i] >= '0' && ps->src[ps->i] <= '9')
                advance(ps);
            add_literal(ps, val_from_dec(ps->src + start, ps->i - start, false),
                        line, col, start);
        } else if (c == '"') {
            if (!parse_text(ps)) return false;
        } else if (c == '\'') {
            if (!parse_name(ps)) return false;
        } else if (kind_of[c]) {
            advance(ps);
            Op *op = add_op(ps, (OpKind)kind_of[c], line, col, start);
            uint32_t index = ps->p->nops - 1;
            if (is_opener(op->kind)) open_bracket(ps, index);
            else if (is_closer(op->kind) && !close_bracket(ps, index)) return false;
            /* A function leaves no pointer where it is defined. */
            else if (op->kind == OP_RETURN && ps->src[ps->p->ops[ps->p->blocks[op->arg - 1].open].start] == '\'')
                add_op(ps, OP_DROP, line, col, start);
            else if (op->kind == OP_SYSTEM && !parse_system(ps, index)) return false;
            else if (op->kind == OP_THREADS && !parse_threads(ps, index)) return false;
        } else {
            /* Show the whole character, or its code if it cannot be shown. */
            char shown[8] = {0};
            size_t n = 0;
            if (c >= 0x20 && c != 0x7f) {
                shown[n++] = (char)c;
                while (n < 4 && ps->i + n < ps->len &&
                       ((unsigned char)ps->src[ps->i + n] & 0xc0) == 0x80) {
                    shown[n] = ps->src[ps->i + n];
                    n++;
                }
                msg_str(ps->err, "unknown character '");
                msg_str(ps->err, shown);
                msg_str(ps->err, "'");
            } else {
                msg_str(ps->err, "unknown character with code ");
                msg_num(ps->err, c);
            }
            return fail(ps, line, col);
        }
    }

    if (ps->nopen) {
        Op *opener = &ps->p->ops[ps->open[ps->nopen - 1]];
        msg_quoted(ps->err, opener->kind);
        msg_str(ps->err, " is never closed");
        ps->err->unfinished = true;
        return fail(ps, opener->line, opener->col);
    }
    return find_functions(ps);
}

bool program_parse(Program *p, const char *file, const char *src, size_t len,
                   Diag *err) {
    return program_parse_after(p, NULL, 0, file, src, len, err);
}

bool program_parse_after(Program *p, const Function *known, uint32_t nknown, const char *file,
                         const char *src, size_t len, Diag *err) {
    memset(p, 0, sizeof *p);
    memset(err, 0, sizeof *err);
    if (len > 0x7fffffff) {
        msg_str(err, "the source is larger than 2 GiB");
        err->line = err->col = 1;
        return false;
    }
    size_t file_len = strlen(file) + 1;
    p->file = ppmp_alloc(file_len);
    memcpy(p->file, file, file_len);
    p->src = ppmp_alloc(len + 1);
    memcpy(p->src, src, len);
    p->src[len] = 0;
    p->src_len = len;

    Parser ps = {.p = p, .src = p->src, .len = len, .line = 1, .col = 1, .err = err,
                 .known = known, .nknown = nknown};
    bool ok = parse_all(&ps);
    ppmp_free(ps.open, ps.open_cap * sizeof *ps.open);
    if (!ok) program_free(p);
    return ok;
}

bool program_uses(const Program *p, OpKind kind) {
    for (uint32_t i = 0; i < p->nops; i++)
        if (p->ops[i].kind == kind) return true;
    return false;
}
PpmpSystem program_system(const Program *p, uint32_t at) {
    const Val text = p->lits[p->ops[at - 1].arg];
    uint8_t s[PPMP_SYSTEM_TEXT];
    const size_t n = val_text_len(text);
    PpmpSystem f;
    val_text_copy(text, s, 0, n);
    ppmp_system_parse(&f, s, n); /* parse_system has seen that it is right */
    return f;
}
bool program_forks(const Program *p) {
    static const char *const those[] = {"wait", "fork", "vfork", "daemon", "exec", "posix_spawn"};
    for (uint32_t i = 1; i < p->nops; i++) {
        if (p->ops[i].kind != OP_SYSTEM) continue;
        const PpmpSystem f = program_system(p, i);
        for (size_t k = 0; k < sizeof those / sizeof *those; k++)
            if (!strncmp(f.name, those[k], strlen(those[k]))) return true;
    }
    return false;
}

void program_free(Program *p) {
    for (uint32_t i = 0; i < p->nlits; i++) val_drop(p->lits[i]);
    ppmp_free(p->lits, p->lits_cap * sizeof *p->lits);
    ppmp_free(p->ops, p->ops_cap * sizeof *p->ops);
    ppmp_free(p->blocks, p->blocks_cap * sizeof *p->blocks);
    ppmp_free(p->names, p->names_cap * sizeof *p->names);
    ppmp_free(p->uses, p->uses_cap * sizeof *p->uses);
    if (p->file) ppmp_free(p->file, strlen(p->file) + 1);
    ppmp_free(p->src, p->src_len + 1);
    memset(p, 0, sizeof *p);
}

/* What the code from operation i on, up to the end of its block, does with the cell at home. */
typedef enum { SEEN, REPLACED, LEFT } Fate;
/* `home` is NULL if nobody knows where that is. `away` says that MP is at another cell. */
static Fate fate_of(const Program *p, uint32_t i, const Val *home, bool *away, int *steps) {
    const Op *ops = p->ops;
    for (; i < p->nops && --*steps > 0; i++) {
        switch ((OpKind)ops[i].kind) {
        case OP_SET:
            if (!*away) return REPLACED;
            break;
        case OP_GET:
            if (!*away) return SEEN;
            break;
        case OP_GOTO: /* going to the same cell again, as in `3t g 1+ 3t s`, changes nothing */
            if (!home || ops[i - 1].kind != OP_PUSH || !val_is_small(p->lits[ops[i - 1].arg])) return SEEN;
            *away = p->lits[ops[i - 1].arg] != *home;
            break;
        case OP_BLOCK: { /* for an if, or this is too hard */
            const uint32_t first = i + 1, then = p->blocks[ops[i].arg - 1].close + 1;
            const bool two = then < p->nops && ops[then].kind == OP_BLOCK;
            i = two ? p->blocks[ops[then].arg - 1].close + 1 : then;
            if (i >= p->nops || ops[i].kind != (two ? OP_IF_ELSE : OP_IF)) return SEEN;
            bool other = *away;
            const Fate a = fate_of(p, first, home, away, steps), b = two ? fate_of(p, then + 1, home, &other, steps) : LEFT;
            if (a == SEEN || b == SEEN) return SEEN;
            if (a == REPLACED && b == REPLACED) return REPLACED;
            if (a == LEFT && b == LEFT && *away != other) return SEEN;
            if (a == REPLACED) *away = other;
            break;
        }
        case OP_PUSH: case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
        case OP_NEG: case OP_AND: case OP_OR: case OP_XOR: case OP_EQ: case OP_LT: case OP_GT: case OP_NOT:
        case OP_RAND: case OP_DUP: case OP_DROP: case OP_SWAP: case OP_OVER: case OP_ROT:
        case OP_WHERE: case OP_JOIN: case OP_LENGTH: case OP_TO_INT: case OP_SPLIT:
        case OP_CUT: case OP_FIRST: case OP_PREPEND: case OP_WRITE: case OP_PRINT:
        case OP_FIXED: case OP_LINE: case OP_NUMBER:
            break;
        case OP_RETURN: return LEFT;
        default: return SEEN;
        }
    }
    return SEEN;
}
bool cell_is_replaced(const Program *p, uint32_t at) {
    const Op *ops = p->ops;
    const bool known = at >= 2 && ops[at - 1].kind == OP_GOTO && ops[at - 2].kind == OP_PUSH && val_is_small(p->lits[ops[at - 2].arg]);
    const Val *home = known ? &p->lits[ops[at - 2].arg] : NULL;
    bool away = false;
    int steps = 40;
    for (uint32_t i = at + 1;;) {
        const Fate fate = fate_of(p, i, home, &away, &steps);
        if (fate != LEFT) return fate == REPLACED;
        /* From the end of a block for an if on to what comes after that. */
        while (ops[i].kind != OP_RETURN) i = ops[i].kind == OP_BLOCK ? p->blocks[ops[i].arg - 1].close + 1 : i + 1;
        i++;
        if (i < p->nops && ops[i].kind == OP_BLOCK) {
            i = p->blocks[ops[i].arg - 1].close + 1;
            if (i >= p->nops || ops[i].kind != OP_IF_ELSE) return false;
        } else if (i >= p->nops || (ops[i].kind != OP_IF && ops[i].kind != OP_IF_ELSE)) {
            return false;
        }
        i++;
    }
}
