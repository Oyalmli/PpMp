/* Part of emit.c: what a program begins with that was run up to some place when
 * it was built, see precompute.h. The function restore() puts it there. */

#define START_HELD 8
/* The values that a program has on the stack when it starts from there. Those
 * above them are small numbers that the C code has in it. */
static size_t start_on_stack(const Start *s) {
    const Rt *rt = &s->in.rt;
    size_t n = rt->sp;
    while (n && rt->sp - n < START_HELD && val_is_small(rt->stack[n - 1])) n--;
    return n;
}

/* Bytes as a C string, which a compiler reads much faster than a list. */
static void byte_string(FILE *out, const uint8_t *p, size_t n) {
    int width = 0;
    fputs("\n        \"", out);
    for (size_t i = 0; i < n; i++) {
        if (width > 90) fputs("\"\n        \"", out), width = 0;
        if (p[i] == '"' || p[i] == '\\' || p[i] == '?') width += fprintf(out, "\\%c", p[i]);
        else if (p[i] < 0x20 || p[i] >= 0x7f) width += fprintf(out, "\\%03o", p[i]);
        else fputc(p[i], out), width++;
    }
    fputc('"', out);
}

/* Starts a line with an array `d` of n things that has these bytes. */
static void data(FILE *out, const char *type, const void *p, size_t size, size_t n) {
    fprintf(out, "    { static const union { char bytes[%zu]; %s v[%zu]; } d = {", size + 1, type, n);
    byte_string(out, p, size);
    fputs("};\n      ", out);
}

/* A Val that the caller gets, as a C expression. */
static void start_val(FILE *out, Val v) {
    if (val_is_small(v)) {
        fprintf(out, "val_of_small(INT64_C(%lld))", (long long)val_small(v));
        return;
    }
    size_t n = (size_t)val_text_len(v);
    uint8_t *bytes = malloc(n ? n : 1);
    if (!bytes) ppmp_fatal("out of memory");
    val_text_copy(v, bytes, 0, n);
    fprintf(out, "%s(val_from_bytes((const uint8_t *)", val_is_neg(v) ? "val_neg" : "");
    byte_string(out, bytes, n);
    fprintf(out, ", %zu))", n);
    free(bytes);
}

/* If the program had these in C variables until now, those of `was` are all that is not on
 * the tape yet. */
static void start_cells(const Gen *g, FILE *out, const Start *start, const Ranges *was) {
    Cell *cells = malloc((start->ncells + 1) * sizeof *cells);
    size_t n = 0;
    if (!cells) ppmp_fatal("out of memory");
    for (size_t i = 0; i < start->ncells; i++) {
        const Cell c = start->cells[i];
        int own = -1;
        for (int k = 0; k < ranges_owned(g->ranges) && own < 0; k++)
            if (ranges_owned_cell(g->ranges, k) == c.pos && ranges_owned_by(g->ranges, k, false)) own = k;
        if (own < 0) {
            bool there = was;
            for (int k = 0; k < ranges_owned(was) && there; k++) there = ranges_owned_cell(was, k) != c.pos;
            if (!there) cells[n++] = c;
            continue;
        }
        const OwnKind kind = own_kind(g->ranges, g->wides, own);
        fprintf(out, kind == OWN_WORD ? "    %2$s = %1$s(" : "    %s(%s, ", kind == OWN_WORD ? "n_word_of" : kind == OWN_WIDE ? "OWN_SET_WIDE" : "OWN_SET", ranges_cell_name(c.pos).s);
        start_val(out, c.v);
        fputs(");\n", out);
    }

    /* Cells that are close together go in one row, with the zeros between them. */
    const size_t size = (size_t)ranges_cells(g->ranges, false)->bits / 8;
    for (size_t i = 0; i < n;) {
        if (!val_is_small(cells[i].v)) {
            fprintf(out, "    tape_put(&R.tape, INT64_C(%lld), ", (long long)cells[i].pos);
            start_val(out, cells[i].v);
            fputs(");\n", out);
            i++;
            continue;
        }
        size_t k = i + 1;
        while (k < n && val_is_small(cells[k].v) && cells[k].pos - cells[k - 1].pos <= 32) k++;
        const size_t count = (size_t)(cells[k - 1].pos - cells[i].pos) + 1;
        uint8_t *bytes = calloc(count, size);
        if (!bytes) ppmp_fatal("out of memory");
        /* The low bits of the Val, as near_of has it. */
        for (size_t j = i; j < k; j++) {
            const uint64_t near = ranges_words(g->ranges) ? (uint64_t)val_small(cells[j].v) : cells[j].v;
            memcpy(bytes + (size_t)(cells[j].pos - cells[i].pos) * size, &near, size);
        }
        data(out, "Near", bytes, count * size, count);
        fprintf(out, "ppmp_start_cells(&R, INT64_C(%lld), d.v, %zu); }\n", (long long)cells[i].pos, count);
        free(bytes);
        i = k;
    }
    free(cells);
}

/* Ends the program's list of functions with restore(). */
static void emit_start(const Gen *g, FILE *out) {
    const Start *s = g->start;
    fputs("\nstatic void restore(void) {\n", out);
    if (s) {
        const Rt *rt = &s->in.rt;
        fprintf(out, "    /* The program has taken %llu steps when it was built. */\n", (unsigned long long)s->steps);
        if (s->out.len) {
            data(out, "uint8_t", s->out.p, s->out.len, s->out.len);
            fprintf(out, "ppmp_out(&R, d.v, %zu); }\n", s->out.len);
        }
        if (s->at < g->p->nops) { /* or nothing looks at the rest */
            const size_t sp = start_on_stack(s);
            for (size_t i = 0; i < sp;) {
                size_t k = i;
                while (k < sp && val_is_small(rt->stack[k])) k++;
                if (k > i) {
                    data(out, "Val", rt->stack + i, (k - i) * sizeof(Val), k - i);
                    fprintf(out, "ppmp_start_stack(&R, d.v, %zu); }\n", k - i);
                } else {
                    fputs("    ppmp_push(&R, ", out);
                    start_val(out, rt->stack[k++]);
                    fputs(");\n", out);
                }
                i = k;
            }
            start_cells(g, out, s, NULL);
            size_t at = 0;
            for (MapSlot *slot; map_next(&rt->map, &at, &slot);) {
                fputs("    ppmp_start_key(&R, ", out);
                start_val(out, slot->key);
                fputs(", ", out);
                start_val(out, slot->v);
                fputs(");\n", out);
            }
            fprintf(out, "    R.mp = INT64_C(%lld);\n", (long long)rt->mp);
        }
    }
    fputs("}\n", out);
}
