#define _GNU_SOURCE
#include "common.h"
#include "commands.h"
#include "cli.h"
#include "recovery_int.h"
#include "recovery_metadata.h"
#include "fsutil.h"
#include "toml.h"
#include "output_path.h"

#include <stdio.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <dirent.h>
#include <sys/wait.h>
#include <unistd.h>

static int write_recovered_file(const char *path,
                                const unsigned char *data, size_t size) {
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
    size_t done = 0;
    if (fd < 0) return -1;
    while (done < size) {
        ssize_t n = write(fd, data + done, size - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(fd); unlink(path); return -1; }
        done += (size_t)n;
    }
    {
        int failed = fsync(fd) != 0;
        if (close(fd) != 0) failed = 1;
        if (failed) { unlink(path); return -1; }
    }
    return 0;
}


static void project_name_from_binary(const char *bin, char *name, size_t cap) {
    const char *base = strrchr(bin, '/');
    size_t n = 0;
    base = base ? base + 1 : bin;
    while (*base && n + 1 < cap) {
        unsigned char c = (unsigned char)*base++;
        if (isalnum(c) || c == '_') name[n++] = (char)tolower(c);
        else if (n && name[n - 1] != '_') name[n++] = '_';
    }
    while (n && name[n - 1] == '_') n--;
    if (!n) { snprintf(name, cap, "recovered"); return; }
    if (isdigit((unsigned char)name[0]) && n + 2 < cap) {
        memmove(name + 1, name, n);
        name[0] = 'p';
        n++;
    }
    name[n] = 0;
}

static int write_project_manifest(const char *bin, const char *root) {
    char name[128], path[PAXSY_PATH_MAX], toml[1024];
    project_name_from_binary(bin, name, sizeof(name));
    if (snprintf(path, sizeof(path), "%s/%s.toml", root, name) >=
        (int)sizeof(path)) return -1;
    if (access(path, F_OK) == 0) return 0;
    snprintf(toml, sizeof(toml),
        "[project]\nname = \"%s\"\nversion = \"0.1.0\"\n\n"
        "[build]\ntarget = \"elf\"\noptimization = \"0\"\n"
        "output = \"build/%s\"\n", name, name);
    return write_recovered_file(path, (const unsigned char *)toml,
                                strlen(toml));
}

static int recover_embedded_sources(const char *bin,
                                    const PaxsySourceArchive *archive) {
    char output[PAXSY_PATH_MAX];
    if (snprintf(output, sizeof(output), "%s.recovered", bin) >=
        (int)sizeof(output)) return -1;
    if (mkdir(output, 0755) != 0) {
        fprintf(stderr,
                "recovery: output directory '%s' already exists or cannot be created\n",
                output);
        return -1;
    }
    for (size_t i = 0; i < archive->count; i++) {
        char path[PAXSY_PATH_MAX], parent[PAXSY_PATH_MAX];
        char *slash;
        if (snprintf(path, sizeof(path), "%s/%s", output,
                     archive->files[i].path) >= (int)sizeof(path))
            goto fail;
        snprintf(parent, sizeof(parent), "%s", path);
        slash = strrchr(parent, '/');
        if (slash) {
            *slash = 0;
            if (fs_mkdir_p(parent) != 0) goto fail;
        }
        if (write_recovered_file(path, archive->files[i].data,
                                 archive->files[i].size) != 0) goto fail;
    }
    if (write_project_manifest(bin, output) != 0) goto fail;
    printf("Recovered %zu source files: %s\n", archive->count, output);
    return 0;
fail:
    fprintf(stderr, "recovery: failed while restoring source files\n");
    fs_remove_tree(output);
    return -1;
}

/* A binary without source metadata is translated from its disassembled
 * instruction stream. Only complete semantic translations are emitted. */
typedef struct {
    unsigned long long address;
    char text[2048];
    unsigned long long branch_target;
    int has_branch_target;
    int is_target;
} RecoveryInsn;

static int recovery_is_branch(const char *mnemonic) {
    return mnemonic[0] == 'j' || strcmp(mnemonic, "loop") == 0 ||
           strcmp(mnemonic, "loope") == 0 || strcmp(mnemonic, "loopne") == 0;
}

static int recovery_parse_insn(const char *line, RecoveryInsn *insn) {
    char *end;
    const char *p;
    unsigned long long address;
    size_t n;
    if (!line || line[0] != ' ' || strlen(line) < 67) return 0;
    errno = 0;
    address = strtoull(line, &end, 16);
    if (end == line || errno || *end != ' ') return 0;
    p = line + 67;
    while (*p == ' ') p++;
    n = strlen(p);
    while (n && (p[n - 1] == '\n' || p[n - 1] == '\r')) n--;
    if (!n || n >= sizeof(insn->text)) return 0;
    memcpy(insn->text, p, n);
    insn->text[n] = 0;
    insn->address = address;
    insn->has_branch_target = 0;
    insn->branch_target = 0;
    insn->is_target = 0;
    {
        char mnemonic[32] = {0};
        size_t m = 0;
        while (insn->text[m] && !isspace((unsigned char)insn->text[m]) &&
               m + 1 < sizeof(mnemonic)) {
            mnemonic[m] = (char)tolower((unsigned char)insn->text[m]);
            m++;
        }
        if (recovery_is_branch(mnemonic)) {
            const char *operand = insn->text + m;
            char *target_end;
            unsigned long long target;
            while (*operand && isspace((unsigned char)*operand)) operand++;
            errno = 0;
            target = strtoull(operand, &target_end, 16);
            if (target_end != operand && !errno &&
                (*target_end == ' ' || *target_end == '<' || *target_end == '\0')) {
                insn->branch_target = target;
                insn->has_branch_target = 1;
            }
        }
    }
    return 1;
}

static size_t recovery_find_address(const RecoveryInsn *items, size_t count,
                                    unsigned long long address) {
    size_t lo = 0, hi = count;
    /* objdump emits each function in ascending address order. */
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (items[mid].address < address) lo = mid + 1;
        else hi = mid;
    }
    return lo < count && items[lo].address == address ? lo : count;
}

typedef struct {
    size_t basic_blocks;
    size_t reachable_blocks;
    size_t control_edges;
    size_t conditional_branches;
    size_t back_edges;              /* address-order retreating edges */
    size_t natural_loop_back_edges; /* edges whose target dominates source */
    size_t natural_loops;            /* distinct natural-loop headers */
    size_t unresolved_targets;
    size_t register_definitions;
    size_t register_merge_candidates;
    size_t phi_nodes;
    size_t phi_incoming_operands;
    size_t branch_phi_nodes;
    size_t branch_phi_values_resolved;
    size_t branch_phi_values_unresolved;
    size_t branch_phi_values_ambiguous;
    size_t register_reads;
    size_t resolved_register_uses;
    size_t phi_register_uses;
    size_t unresolved_register_uses;
    size_t dataflow_iterations;
    size_t flag_definitions;
    size_t flag_uses;
    size_t resolved_flag_uses;
    size_t unresolved_flag_uses;
    size_t phi_flag_uses;
    size_t flag_phi_nodes;
    size_t flag_dataflow_iterations;
    size_t flag_bit_definitions;
    size_t flag_bit_uses;
    size_t resolved_flag_bit_uses;
    size_t unresolved_flag_bit_uses;
    size_t resolved_cf_uses;
    size_t unresolved_cf_uses;
    size_t flag_bit_phi_nodes;
    size_t flag_bit_dataflow_iterations;
    size_t symbolic_expression_nodes;
    size_t resolved_symbolic_expressions;
    size_t symbolic_comparisons;
    size_t symbolic_address_expressions;
    size_t typed_register_operands;
    size_t typed_immediate_operands;
    size_t typed_memory_operands;
    size_t unknown_symbolic_operands;
    size_t parsed_memory_addresses;
    size_t unresolved_memory_addresses;
    size_t register_writes_8;
    size_t register_writes_16;
    size_t register_writes_32;
    size_t register_writes_64;
    size_t zero_extending_32bit_writes;
    size_t conservative_partial_register_writes;
    size_t linked_register_operand_definitions;
    size_t linked_memory_address_registers;
    size_t linked_expression_inputs;
    size_t phi_expression_inputs;
    size_t branch_predicates;
    size_t compare_derived_branch_predicates;
    size_t test_derived_branch_predicates;
    size_t unresolved_branch_predicates;
    size_t phi_dependent_branch_predicates;
    size_t cmp_branch_relations_recognized;
    size_t cmp_branch_relations_unclassified;
    size_t cmp_predicates_with_typed_operands;
    size_t test_predicates_with_typed_operands;
    size_t predicates_with_incomplete_operands;
    size_t postdominator_blocks;
    size_t branch_join_candidates;
    size_t simple_diamond_candidates;
    size_t structured_if_regions;
    size_t regions_with_known_conditions;
    size_t regions_with_unknown_conditions;
    size_t postdominator_skipped_large_cfgs;
} RecoveryCFGSummary;

static int recovery_instruction_mnemonic(const RecoveryInsn *insn,
                                         char *out, size_t capacity);
static int recovery_xreg(const char *s);

typedef enum {
    REC_EXPR_COPY = 1, REC_EXPR_ADD, REC_EXPR_SUB, REC_EXPR_MUL,
    REC_EXPR_AND, REC_EXPR_OR, REC_EXPR_XOR, REC_EXPR_COMPARE,
    REC_EXPR_TEST, REC_EXPR_ADDRESS
} RecoveryExprKind;

typedef enum {
    REC_OPERAND_UNKNOWN = 0,
    REC_OPERAND_REGISTER,
    REC_OPERAND_IMMEDIATE,
    REC_OPERAND_MEMORY
} RecoveryOperandKind;

typedef struct {
    RecoveryOperandKind kind;
    int reg;
    unsigned width;
    long long immediate;
    int address_base;
    int address_index;
    unsigned address_scale;
    long long address_displacement;
    unsigned address_valid : 1;
    /* Definition links use the same stable ids as reaching-definitions:
     * positive instruction ids, -2 entry, -1 unknown, <= -3 Phi ids. */
    int value_definition;
    int value_expression_node;
    int value_phi_id;
    int address_base_definition;
    int address_base_expression_node;
    int address_index_definition;
    int address_index_expression_node;
    char text[128];
} RecoveryTypedOperand;

typedef struct {
    size_t instruction_index;
    size_t node_id; /* stable within this function: instruction index + 1 */
    RecoveryExprKind kind;
    int destination_register;
    int reaching_definitions[16];
    size_t reaching_definition_count;
    RecoveryTypedOperand typed_operands[4];
    size_t typed_operand_count;
    unsigned destination_width;
    unsigned destination_zero_extends : 1;
    unsigned destination_partial_write : 1;
    int all_operands_resolved;
} RecoverySymbolicExpr;

static unsigned recovery_operand_register_width(const char *name) {
    static const char *const names8[] = {"al","ah","bl","bh","cl","ch","dl","dh","sil","dil","bpl","spl","r8b","r9b","r10b","r11b","r12b","r13b","r14b","r15b"};
    static const char *const names16[] = {"ax","bx","cx","dx","si","di","bp","sp","ip","cs","ds","es","fs","gs","ss","r8w","r9w","r10w","r11w","r12w","r13w","r14w","r15w"};
    static const char *const names32[] = {"eax","ebx","ecx","edx","esi","edi","ebp","esp","eip","r8d","r9d","r10d","r11d","r12d","r13d","r14d","r15d"};
    for (size_t i=0;i<sizeof(names8)/sizeof(names8[0]);i++) if(!strcmp(name,names8[i])) return 8;
    for (size_t i=0;i<sizeof(names16)/sizeof(names16[0]);i++) if(!strcmp(name,names16[i])) return 16;
    for (size_t i=0;i<sizeof(names32)/sizeof(names32[0]);i++) if(!strcmp(name,names32[i])) return 32;
    if (recovery_xreg(name)>=0) return 64;
    return 0;
}

static unsigned recovery_memory_width(const char *operand) {
    /* Test vector widths before their shared "word ptr" suffix. */
    if (strstr(operand,"xmmword ptr")) return 128;
    if (strstr(operand,"ymmword ptr")) return 256;
    if (strstr(operand,"zmmword ptr")) return 512;
    if (strcasestr(operand,"qword ptr")) return 64;
    if (strcasestr(operand,"dword ptr")) return 32;
    if (strcasestr(operand,"word ptr")) return 16;
    if (strcasestr(operand,"byte ptr")) return 8;
    return 0;
}

static int recovery_parse_memory_address(const char *operand, RecoveryTypedOperand *out) {
    const char *open = strchr(operand, '['), *close = strrchr(operand, ']');
    char inner[128];
    size_t length;
    int registers = 0;
    if (!open || !close || close <= open) return 0;
    length = (size_t)(close - open - 1);
    if (length == 0 || length >= sizeof(inner)) return 0;
    memcpy(inner, open + 1, length);
    inner[length] = 0;
    out->address_base = -1;
    out->address_index = -1;
    out->address_scale = 1;
    out->address_displacement = 0;
    char *cursor = inner;
    while (*cursor) {
        while (isspace((unsigned char)*cursor)) cursor++;
        if (!*cursor) break;
        int sign = 1;
        if (*cursor == '+') cursor++;
        else if (*cursor == '-') { sign = -1; cursor++; }
        while (isspace((unsigned char)*cursor)) cursor++;
        char term[64];
        size_t n = 0;
        while (*cursor && *cursor != '+' && *cursor != '-') {
            if (n + 1 < sizeof(term)) term[n++] = *cursor;
            cursor++;
        }
        while (n && isspace((unsigned char)term[n - 1])) n--;
        while (n && isspace((unsigned char)term[0])) { memmove(term, term + 1, --n); }
        term[n] = 0;
        if (!n) return 0;
        char *star = strchr(term, '*');
        if (star) {
            *star++ = 0;
            char *end = NULL;
            errno = 0;
            long scale = strtol(star, &end, 0);
            if (errno || end == star || *end || (scale != 1 && scale != 2 && scale != 4 && scale != 8)) return 0;
            int reg = recovery_xreg(term);
            if (reg < 0 || sign < 0 || out->address_index >= 0) return 0;
            out->address_index = reg;
            out->address_scale = (unsigned)scale;
            registers++;
        } else {
            int reg = recovery_xreg(term);
            if (!strcmp(term, "rip")) reg = -2;
            if (reg >= 0 || reg == -2) {
                if (sign < 0 || out->address_base != -1 || registers >= 2) return 0;
                out->address_base = reg;
                registers++;
            } else {
                char *end = NULL;
                errno = 0;
                long long value = strtoll(term, &end, 0);
                if (errno == ERANGE || end == term || *end) return 0;
                if ((sign > 0 && out->address_displacement > LLONG_MAX - value) ||
                    (sign < 0 && out->address_displacement < LLONG_MIN + value)) return 0;
                out->address_displacement += sign > 0 ? value : -value;
            }
        }
    }
    if (registers == 0) return 0;
    out->address_valid = 1;
    return 1;
}

static void recovery_parse_typed_operand(const char *source, RecoveryTypedOperand *out) {
    char operand[128];
    size_t n;
    memset(out,0,sizeof(*out));
    out->kind=REC_OPERAND_UNKNOWN; out->reg=-1;
    if(!source) return;
    while(isspace((unsigned char)*source)) source++;
    n=strlen(source); while(n && isspace((unsigned char)source[n-1])) n--;
    if(n>=sizeof(operand)) return;
    memcpy(operand,source,n); operand[n]=0;
    for(size_t i=0;operand[i];i++) operand[i]=(char)tolower((unsigned char)operand[i]);
    snprintf(out->text,sizeof(out->text),"%s",operand);
    out->width=recovery_memory_width(operand);
    if(strchr(operand,'[') && strchr(operand,']')) {
        out->kind=REC_OPERAND_MEMORY;
        recovery_parse_memory_address(operand, out);
        return;
    }
    const char *regtext=operand;
    if(!strncmp(regtext,"byte ptr ",9)) regtext+=9;
    else if(!strncmp(regtext,"word ptr ",9)) regtext+=9;
    else if(!strncmp(regtext,"dword ptr ",10)) regtext+=10;
    else if(!strncmp(regtext,"qword ptr ",10)) regtext+=10;
    while(isspace((unsigned char)*regtext)) regtext++;
    unsigned rw=recovery_operand_register_width(regtext);
    if(rw) {
        out->kind=REC_OPERAND_REGISTER; out->reg=recovery_xreg(regtext);
        if(!out->width) out->width=rw;
        return;
    }
    if(operand[0]=='-' || isdigit((unsigned char)operand[0])) {
        char *end=NULL; errno=0;
        long long value=strtoll(operand,&end,0);
        if(end!=operand && errno!=ERANGE && *end==0) {
            out->kind=REC_OPERAND_IMMEDIATE; out->immediate=value;
        }
    }
}

static size_t recovery_parse_typed_operands(const RecoveryInsn *insn, RecoveryTypedOperand out[4]) {
    const char *p=insn->text;
    while(*p && !isspace((unsigned char)*p)) p++;
    while(isspace((unsigned char)*p)) p++;
    size_t count=0; const char *start=p; int bracket=0;
    for(;;p++) {
        char c=*p;
        if(c=='[') bracket++;
        else if(c==']' && bracket) bracket--;
        if((c==',' && !bracket) || c==0) {
            if(count<4) {
                char part[128]; size_t n=(size_t)(p-start);
                while(n && isspace((unsigned char)start[n-1])) n--;
                while(n && isspace((unsigned char)*start)) { start++; n--; }
                if(n<sizeof(part)) { memcpy(part,start,n); part[n]=0; recovery_parse_typed_operand(part,&out[count]); count++; }
            }
            if(!c || count>=4) break;
            start=p+1;
        }
    }
    return count;
}

static RecoveryExprKind recovery_symbolic_kind(const RecoveryInsn *insn) {
    char mnemonic[32];
    if (recovery_instruction_mnemonic(insn, mnemonic, sizeof(mnemonic)) != 0)
        return 0;
    if (!strcmp(mnemonic, "mov") || !strcmp(mnemonic, "movabs") ||
        !strcmp(mnemonic, "movzx") || !strcmp(mnemonic, "movsx") ||
        !strcmp(mnemonic, "movsxd")) return REC_EXPR_COPY;
    if (!strcmp(mnemonic, "add")) return REC_EXPR_ADD;
    if (!strcmp(mnemonic, "sub")) return REC_EXPR_SUB;
    if (!strcmp(mnemonic, "imul")) return REC_EXPR_MUL;
    if (!strcmp(mnemonic, "and")) return REC_EXPR_AND;
    if (!strcmp(mnemonic, "or")) return REC_EXPR_OR;
    if (!strcmp(mnemonic, "xor")) return REC_EXPR_XOR;
    if (!strcmp(mnemonic, "cmp")) return REC_EXPR_COMPARE;
    if (!strcmp(mnemonic, "test")) return REC_EXPR_TEST;
    if (!strcmp(mnemonic, "lea")) return REC_EXPR_ADDRESS;
    return 0;
}

typedef struct {
    int predecessor_block;
    int reaching_definition;
} RecoveryPhiOperand;

typedef struct {
    int block;
    int reg;
    int value_id;
    RecoveryPhiOperand *operands;
    size_t operand_count;
    size_t use_count;
    int branch_header;
    int true_definition;
    int false_definition;
    unsigned present : 1;
    unsigned branch_associated : 1;
    unsigned branch_ambiguous : 1;
} RecoveryPhiNode;

typedef struct {
    int header_block;
    int true_entry_block;
    int false_entry_block;
    int join_block;
    char condition[16];
    char inverse_condition[16];
    unsigned condition_known : 1;
    size_t branch_instruction_index;
    size_t producer_instruction_index;
    RecoveryTypedOperand predicate_operands[4];
    size_t predicate_operand_count;
    unsigned predicate_kind;
    unsigned predicate_operands_valid : 1;
} RecoveryIfRegion;

typedef struct {
    int successor[2];
    size_t successor_count;
    int *predecessors;
    size_t predecessor_count;
    size_t predecessor_capacity;
} RecoveryCFGBlock;

/* Register reaching-definitions analysis. This is intentionally a conservative
 * merge-candidate analysis, not yet a complete machine-level SSA conversion:
 * every recognized destination write gets a stable definition id, and joins
 * with distinct incoming ids are represented by block/register phi ids. */
static int recovery_xreg(const char *s);
static int recovery_is_conditional_branch(const char *mnemonic);
static int recovery_instruction_mnemonic(const RecoveryInsn *insn,
                                         char *out, size_t capacity);

static int recovery_instruction_def(const RecoveryInsn *insn, int *reg_out) {
    char mnemonic[32], operand[128];
    const char *p, *comma;
    size_t n;
    static const char *const writes[] = {
        "mov", "movabs", "movzx", "movsx", "movsxd", "lea",
        "add", "sub", "imul", "mul", "and", "or", "xor",
        "shl", "sal", "shr", "sar", "inc", "dec", "neg", "not",
        "bsf", "bsr", "tzcnt", "lzcnt", "popcnt", "xchg",
        "cmove", "cmovne", "cmovg", "cmovge", "cmovl", "cmovle",
        "cmova", "cmovae", "cmovb", "cmovbe", "sete", "setne",
        "setg", "setge", "setl", "setle", "seta", "setae",
        "setb", "setbe", "pop"
    };
    if (recovery_instruction_mnemonic(insn, mnemonic, sizeof(mnemonic)) != 0)
        return 0;
    int supported = 0;
    for (size_t i = 0; i < sizeof(writes) / sizeof(writes[0]); i++) {
        if (!strcmp(mnemonic, writes[i])) { supported = 1; break; }
    }
    if (!supported) return 0;
    p = insn->text;
    while (*p && !isspace((unsigned char)*p)) p++;
    while (*p && isspace((unsigned char)*p)) p++;
    comma = strchr(p, ',');
    n = comma ? (size_t)(comma - p) : strlen(p);
    while (n && isspace((unsigned char)p[n - 1])) n--;
    while (n && isspace((unsigned char)*p)) { p++; n--; }
    /* Intel-syntax memory-size qualifiers are not register destinations. */
    if (n >= sizeof(operand)) return 0;
    memcpy(operand, p, n); operand[n] = 0;
    if (strstr(operand, "PTR") || strchr(operand, '[') || strchr(operand, ']'))
        return 0;
    int reg = recovery_xreg(operand);
    if (reg < 0) return 0;
    *reg_out = reg;
    return 1;
}

/* Extract explicit register reads from Intel-syntax operands. This is a
 * syntactic use scanner, not a full x86 decoder: implicit operands and flags
 * are deliberately excluded and documented as such. */
static unsigned recovery_instruction_uses(const RecoveryInsn *insn) {
    char mnemonic[32];
    const char *p, *end;
    unsigned mask = 0;
    int destination = -1;
    int write_only = 0;
    static const char *const write_only_ops[] = {
        "mov", "movabs", "movzx", "movsx", "movsxd", "lea",
        "sete", "setne", "setg", "setge", "setl", "setle",
        "seta", "setae", "setb", "setbe", "pop"
    };
    if (recovery_instruction_mnemonic(insn, mnemonic, sizeof(mnemonic)) != 0)
        return 0;
    p = insn->text;
    while (*p && !isspace((unsigned char)*p)) p++;
    while (*p && isspace((unsigned char)*p)) p++;
    end = p;
    while (*end) end++;
    const char *comma = memchr(p, ',', (size_t)(end - p));
    if (comma) {
        char first[128];
        size_t n = (size_t)(comma - p);
        while (n && isspace((unsigned char)p[n - 1])) n--;
        while (n && isspace((unsigned char)*p)) { p++; n--; }
        if (n && n < sizeof(first)) {
            memcpy(first, p, n); first[n] = 0;
            if (!strchr(first, '[') && !strstr(first, "PTR"))
                destination = recovery_xreg(first);
        }
    }
    for (size_t i = 0; i < sizeof(write_only_ops) / sizeof(write_only_ops[0]); i++)
        if (!strcmp(mnemonic, write_only_ops[i])) { write_only = 1; break; }
    if (destination >= 0 && write_only) {
        /* Destination is omitted below; source and address registers remain. */
    } else {
        destination = -1;
    }
    while (p < end) {
        if (isalnum((unsigned char)*p)) {
            char token[24];
            size_t n = 0;
            while (p < end && (isalnum((unsigned char)*p) || *p == '_')) {
                if (n + 1 < sizeof(token)) token[n++] = (char)tolower((unsigned char)*p);
                p++;
            }
            token[n] = 0;
            int reg = recovery_xreg(token);
            if (reg >= 0 && reg != destination) mask |= 1u << reg;
        } else {
            p++;
        }
    }
    return mask;
}

static int recovery_merge_value(int current, int incoming,
                                int phi_value) {
    if (incoming == -1) return current;
    if (current == -1) return incoming;
    return current == incoming ? current : phi_value;
}

/* Return 1 for instructions that define the condition-code set used by
 * ordinary Jcc/CMOVcc/SETcc conditions, -1 when the instruction may alter
 * flags without a complete model, and 0 when it preserves flags. */
static int recovery_flag_effect(const RecoveryInsn *insn) {
    char mnemonic[32];
    static const char *const full_defs[] = {
        "cmp", "test", "add", "sub", "and", "or", "xor"
    };
    static const char *const preserves[] = {
        "mov", "movabs", "movzx", "movsx", "movsxd", "lea",
        "push", "pushq", "pop", "popq", "nop", "nopw", "nopl",
        "jmp", "jmpq", "ret", "retq", "leave", "leaveq",
        "cmove", "cmovne", "cmovz", "cmovnz", "cmovg", "cmovge",
        "cmovl", "cmovle", "cmova", "cmovae", "cmovb", "cmovbe",
        "sete", "setne", "setz", "setnz", "setg", "setge", "setl",
        "setle", "seta", "setae", "setb", "setbe"
    };
    if (recovery_instruction_mnemonic(insn, mnemonic, sizeof(mnemonic)) != 0)
        return -1;
    for (size_t i = 0; i < sizeof(full_defs) / sizeof(full_defs[0]); i++)
        if (!strcmp(mnemonic, full_defs[i])) return 1;
    for (size_t i = 0; i < sizeof(preserves) / sizeof(preserves[0]); i++)
        if (!strcmp(mnemonic, preserves[i])) return 0;
    if (strncmp(mnemonic, "cmov", 4) == 0 ||
        strncmp(mnemonic, "set", 3) == 0) return 0;
    /* Conditional branches consume flags but do not modify them. */
    if (recovery_is_conditional_branch(mnemonic) &&
        strcmp(mnemonic, "jcxz") && strcmp(mnemonic, "jecxz") &&
        strcmp(mnemonic, "jrcxz") && strcmp(mnemonic, "loop") &&
        strcmp(mnemonic, "loope") && strcmp(mnemonic, "loopne"))
        return 0;
    if (!strcmp(mnemonic, "loop") || !strcmp(mnemonic, "jecxz") ||
        !strcmp(mnemonic, "jrcxz") || !strcmp(mnemonic, "jcxz")) return 0;
    /* INC/DEC preserve CF while changing the other flags; shifts, multiply,
     * carry operations and unclassified instructions are not fully modeled. */
    return -1;
}

static int recovery_instruction_reads_flags(const RecoveryInsn *insn) {
    char mnemonic[32];
    if (recovery_instruction_mnemonic(insn, mnemonic, sizeof(mnemonic)) != 0)
        return 0;
    if (recovery_is_conditional_branch(mnemonic))
        return strcmp(mnemonic, "loop") != 0 &&
               strcmp(mnemonic, "jecxz") != 0 &&
               strcmp(mnemonic, "jrcxz") != 0 &&
               strcmp(mnemonic, "jcxz") != 0;
    return strncmp(mnemonic, "cmov", 4) == 0 ||
           strncmp(mnemonic, "set", 3) == 0;
}

static int recovery_merge_flag_value(int current, int incoming,
                                     int phi_value) {
    if (incoming == 0) return current;
    if (current == 0) return incoming;
    if (current == -1 || incoming == -1) return -1;
    return current == incoming ? current : phi_value;
}

/* Independent RFLAGS bit model: CF, PF, AF, ZF, SF, OF.  A bit may be
 * defined by an instruction, conservatively clobbered, or preserved. */
enum { REC_FLAG_CF, REC_FLAG_PF, REC_FLAG_AF, REC_FLAG_ZF,
       REC_FLAG_SF, REC_FLAG_OF, REC_FLAG_COUNT };
#define REC_FLAG_BIT(f) (1u << (f))
#define REC_FLAG_ALL ((1u << REC_FLAG_COUNT) - 1u)

static unsigned recovery_flag_def_mask(const RecoveryInsn *insn) {
    char m[32];
    if (recovery_instruction_mnemonic(insn, m, sizeof(m)) != 0) return 0;
    const unsigned arithmetic = REC_FLAG_ALL;
    const unsigned logical = REC_FLAG_BIT(REC_FLAG_CF) | REC_FLAG_BIT(REC_FLAG_PF) |
        REC_FLAG_BIT(REC_FLAG_ZF) | REC_FLAG_BIT(REC_FLAG_SF) | REC_FLAG_BIT(REC_FLAG_OF);
    if (!strcmp(m,"cmp") || !strcmp(m,"add") || !strcmp(m,"sub")) return arithmetic;
    if (!strcmp(m,"test") || !strcmp(m,"and") || !strcmp(m,"or") || !strcmp(m,"xor")) return logical;
    if (!strcmp(m,"inc") || !strcmp(m,"dec")) return arithmetic & ~REC_FLAG_BIT(REC_FLAG_CF);
    /* Shift counts may be zero (preserving all flags), and OF/AF have
     * count-dependent or undefined results. Until count semantics are
     * decoded, do not claim any individual shift flag as a definition. */
    return 0;
}

static unsigned recovery_flag_clobber_mask(const RecoveryInsn *insn) {
    char m[32];
    if (recovery_instruction_mnemonic(insn, m, sizeof(m)) != 0) return REC_FLAG_ALL;
    if (!strcmp(m,"test") || !strcmp(m,"and") || !strcmp(m,"or") || !strcmp(m,"xor"))
        return REC_FLAG_BIT(REC_FLAG_AF);
    if (!strcmp(m,"shl") || !strcmp(m,"sal") || !strcmp(m,"shr") || !strcmp(m,"sar"))
        return REC_FLAG_ALL;
    if (recovery_flag_def_mask(insn)) return 0;
    if (recovery_flag_effect(insn) == 0) return 0;
    return REC_FLAG_ALL;
}

static unsigned recovery_condition_flag_mask(const RecoveryInsn *insn) {
    char m[32];
    if (recovery_instruction_mnemonic(insn, m, sizeof(m)) != 0) return 0;
    const char *cc = NULL;
    if (!strncmp(m,"cmov",4)) cc=m+4;
    else if (!strncmp(m,"set",3)) cc=m+3;
    else if (m[0]=='j' && strcmp(m,"jmp") && strcmp(m,"jmpq")) cc=m+1;
    if (!cc) return 0;
    if (!strcmp(cc,"o") || !strcmp(cc,"no")) return REC_FLAG_BIT(REC_FLAG_OF);
    if (!strcmp(cc,"b") || !strcmp(cc,"c") || !strcmp(cc,"nae") ||
        !strcmp(cc,"ae") || !strcmp(cc,"nb") || !strcmp(cc,"nc")) return REC_FLAG_BIT(REC_FLAG_CF);
    if (!strcmp(cc,"e") || !strcmp(cc,"z") || !strcmp(cc,"ne") || !strcmp(cc,"nz")) return REC_FLAG_BIT(REC_FLAG_ZF);
    if (!strcmp(cc,"be") || !strcmp(cc,"na") || !strcmp(cc,"a") || !strcmp(cc,"nbe"))
        return REC_FLAG_BIT(REC_FLAG_CF) | REC_FLAG_BIT(REC_FLAG_ZF);
    if (!strcmp(cc,"s") || !strcmp(cc,"ns")) return REC_FLAG_BIT(REC_FLAG_SF);
    if (!strcmp(cc,"p") || !strcmp(cc,"pe") || !strcmp(cc,"np") || !strcmp(cc,"po")) return REC_FLAG_BIT(REC_FLAG_PF);
    if (!strcmp(cc,"l") || !strcmp(cc,"nge") || !strcmp(cc,"ge") || !strcmp(cc,"nl"))
        return REC_FLAG_BIT(REC_FLAG_SF) | REC_FLAG_BIT(REC_FLAG_OF);
    if (!strcmp(cc,"le") || !strcmp(cc,"ng") || !strcmp(cc,"g") || !strcmp(cc,"nle"))
        return REC_FLAG_BIT(REC_FLAG_ZF) | REC_FLAG_BIT(REC_FLAG_SF) | REC_FLAG_BIT(REC_FLAG_OF);
    return 0;
}

static int recovery_instruction_mnemonic(const RecoveryInsn *insn,
                                         char *out, size_t capacity) {
    size_t n = 0;
    while (insn->text[n] && !isspace((unsigned char)insn->text[n])) {
        if (n + 1 >= capacity) return -1;
        out[n] = (char)tolower((unsigned char)insn->text[n]);
        n++;
    }
    out[n] = 0;
    return n ? 0 : -1;
}

static int recovery_is_conditional_branch(const char *mnemonic) {
    return (mnemonic[0] == 'j' && strcmp(mnemonic, "jmp") != 0 &&
            strcmp(mnemonic, "jmpq") != 0) ||
           strcmp(mnemonic, "loop") == 0 ||
           strcmp(mnemonic, "loope") == 0 ||
           strcmp(mnemonic, "loopne") == 0;
}

/* Return the flag producer class only when every flag consumed by this Jcc
 * comes from the same concrete instruction.  A Phi or mixed-origin set is
 * deliberately not guessed into a source-level predicate. */
/* Classify the relation represented by a Jcc after CMP. Intel syntax CMP
 * computes destination - source. This classification records semantics only;
 * it does not yet emit a Paxsy expression or claim operand types. */
static int recovery_cmp_jcc_relation(const RecoveryInsn *branch) {
    char mnemonic[32];
    if (recovery_instruction_mnemonic(branch, mnemonic, sizeof(mnemonic)) != 0)
        return 0;
    if (!strcmp(mnemonic, "je") || !strcmp(mnemonic, "jz") ||
        !strcmp(mnemonic, "jne") || !strcmp(mnemonic, "jnz")) return 1; /* equality */
    if (!strcmp(mnemonic, "jl") || !strcmp(mnemonic, "jnge") ||
        !strcmp(mnemonic, "jle") || !strcmp(mnemonic, "jng") ||
        !strcmp(mnemonic, "jg") || !strcmp(mnemonic, "jnle") ||
        !strcmp(mnemonic, "jge") || !strcmp(mnemonic, "jnl")) return 2; /* signed */
    if (!strcmp(mnemonic, "jb") || !strcmp(mnemonic, "jc") ||
        !strcmp(mnemonic, "jnae") || !strcmp(mnemonic, "jbe") ||
        !strcmp(mnemonic, "jna") || !strcmp(mnemonic, "ja") ||
        !strcmp(mnemonic, "jnbe") || !strcmp(mnemonic, "jae") ||
        !strcmp(mnemonic, "jnb") || !strcmp(mnemonic, "jnc")) return 3; /* unsigned */
    if (!strcmp(mnemonic, "jo") || !strcmp(mnemonic, "jno") ||
        !strcmp(mnemonic, "js") || !strcmp(mnemonic, "jns")) return 4; /* overflow/sign */
    if (!strcmp(mnemonic, "jp") || !strcmp(mnemonic, "jpe") ||
        !strcmp(mnemonic, "jnp") || !strcmp(mnemonic, "jpo")) return 5; /* parity */
    return 0;
}

static int recovery_branch_predicate_source(const RecoveryInsn *branch,
                                            const int flag_defs[REC_FLAG_COUNT],
                                            const RecoveryInsn *items,
                                            size_t count,
                                            size_t *producer_index) {
    if (producer_index) *producer_index = SIZE_MAX;
    char mnemonic[32], producer[32];
    if (recovery_instruction_mnemonic(branch, mnemonic, sizeof(mnemonic)) != 0 ||
        mnemonic[0] != 'j' || !strcmp(mnemonic, "jmp") || !strcmp(mnemonic, "jmpq"))
        return 0;
    unsigned required = recovery_condition_flag_mask(branch);
    if (!required) return 0;
    int definition = 0;
    for (int flag = 0; flag < REC_FLAG_COUNT; flag++) {
        if (!(required & REC_FLAG_BIT(flag))) continue;
        int current = flag_defs[flag];
        if (current < -2) return -2; /* control-flow Phi */
        if (current <= 0) return 0;
        if (definition && definition != current) return 0;
        definition = current;
    }
    if (!definition || (size_t)definition > count) return 0;
    if (producer_index) *producer_index = (size_t)definition - 1;
    if (recovery_instruction_mnemonic(&items[(size_t)definition - 1],
                                      producer, sizeof(producer)) != 0) return 0;
    if (!strcmp(producer, "cmp")) return 1;
    if (!strcmp(producer, "test")) return 2;
    return 0;
}

static int recovery_is_return(const char *mnemonic) {
    return strcmp(mnemonic, "ret") == 0 || strcmp(mnemonic, "retq") == 0 ||
           strcmp(mnemonic, "iret") == 0 || strcmp(mnemonic, "iretq") == 0;
}

static int recovery_cfg_add_edge(RecoveryCFGBlock *blocks, size_t from,
                                 size_t to) {
    RecoveryCFGBlock *source = &blocks[from];
    RecoveryCFGBlock *target = &blocks[to];
    for (size_t i = 0; i < source->successor_count; i++)
        if (source->successor[i] == (int)to) return 0;
    if (source->successor_count >= 2) return -1;
    source->successor[source->successor_count++] = (int)to;
    if (target->predecessor_count == target->predecessor_capacity) {
        size_t cap = target->predecessor_capacity ?
                     target->predecessor_capacity * 2 : 4;
        int *next;
        if (cap < target->predecessor_capacity || cap > SIZE_MAX / sizeof(*next))
            return -1;
        next = realloc(target->predecessors, cap * sizeof(*next));
        if (!next) return -1;
        target->predecessors = next;
        target->predecessor_capacity = cap;
    }
    target->predecessors[target->predecessor_count++] = (int)from;
    return 0;
}

static int recovery_cfg_intersect(const int *idom, const int *rpo_index,
                                  int left, int right) {
    while (left != right) {
        while (rpo_index[left] > rpo_index[right]) left = idom[left];
        while (rpo_index[right] > rpo_index[left]) right = idom[right];
    }
    return left;
}

/* Return the canonical inverse condition for a Jcc mnemonic. The taken
 * edge is the true edge; the fall-through edge is the false edge. Keeping the
 * inverse explicitly makes later region emission independent of successor
 * insertion order. Loop/count branches are deliberately not treated as Jcc. */
static const char *recovery_inverse_jcc(const char *mnemonic) {
    static const struct { const char *name, *inverse; } pairs[] = {
        {"jo","jno"},{"jno","jo"},{"jb","jae"},{"jc","jae"},
        {"jnae","jae"},{"jae","jb"},{"jnb","jb"},{"jnc","jb"},
        {"je","jne"},{"jz","jne"},{"jne","je"},{"jnz","je"},
        {"jbe","ja"},{"jna","ja"},{"ja","jbe"},{"jnbe","jbe"},
        {"js","jns"},{"jns","js"},{"jp","jnp"},{"jpe","jnp"},
        {"jnp","jp"},{"jpo","jp"},{"jl","jge"},{"jnge","jge"},
        {"jge","jl"},{"jnl","jl"},{"jle","jg"},{"jng","jg"},
        {"jg","jle"},{"jnle","jle"}
    };
    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++)
        if (!strcmp(mnemonic, pairs[i].name)) return pairs[i].inverse;
    return NULL;
}

/* Conservative post-dominator analysis over reachable blocks. A synthetic
 * exit is represented by bit nblocks and receives edges from all real exits.
 * The resulting join candidates are only structural evidence: a simple
 * diamond is counted when each arm is either empty or exactly one block that
 * flows directly to the common join. */
static int recovery_cfg_analyze_postdominators(const RecoveryCFGBlock *blocks,
                                                const unsigned char *seen,
                                                size_t nblocks,
                                                const RecoveryInsn *items,
                                                const size_t *block_start,
                                                size_t instruction_count,
                                                RecoveryCFGSummary *summary,
                                                RecoveryIfRegion *regions,
                                                size_t *region_count) {
    size_t nodes = nblocks + 1;
    size_t words = (nodes + 63) / 64;
    if (!nblocks) return 0;
    if (nblocks > 2048) {
        summary->postdominator_skipped_large_cfgs++;
        return 0;
    }
    if (words > SIZE_MAX / nodes ||
        nodes * words > SIZE_MAX / sizeof(uint64_t)) return -1;
    uint64_t *sets = calloc(nodes * words, sizeof(*sets));
    uint64_t *next = calloc(words, sizeof(*next));
    if (!sets || !next) { free(sets); free(next); return -1; }
    const size_t exit_node = nblocks;
    for (size_t b = 0; b < nblocks; b++) {
        if (!seen[b]) continue;
        uint64_t *set = &sets[b * words];
        if (blocks[b].successor_count == 0) {
            set[b / 64] |= UINT64_C(1) << (b % 64);
            set[exit_node / 64] |= UINT64_C(1) << (exit_node % 64);
        } else {
            for (size_t n = 0; n < nodes; n++)
                if (n == exit_node || (n < nblocks && seen[n]))
                    set[n / 64] |= UINT64_C(1) << (n % 64);
        }
    }
    int changed = 1;
    size_t iterations = 0;
    size_t limit = nodes * nodes + 4;
    while (changed && iterations++ < limit) {
        changed = 0;
        for (size_t b = 0; b < nblocks; b++) {
            if (!seen[b] || blocks[b].successor_count == 0) continue;
            for (size_t w = 0; w < words; w++)
                next[w] = UINT64_MAX;
            for (size_t si = 0; si < blocks[b].successor_count; si++) {
                size_t succ = (size_t)blocks[b].successor[si];
                const uint64_t *succ_set = &sets[succ * words];
                for (size_t w = 0; w < words; w++) next[w] &= succ_set[w];
            }
            next[b / 64] |= UINT64_C(1) << (b % 64);
            uint64_t *current = &sets[b * words];
            if (memcmp(current, next, words * sizeof(*next)) != 0) {
                memcpy(current, next, words * sizeof(*next));
                changed = 1;
            }
        }
    }
    if (changed) { free(sets); free(next); return 0; }
    for (size_t b = 0; b < nblocks; b++) {
        if (!seen[b]) continue;
        summary->postdominator_blocks++;
        if (blocks[b].successor_count != 2) continue;
        const uint64_t *set = &sets[b * words];
        size_t join = SIZE_MAX, best_count = 0;
        for (size_t candidate = 0; candidate < nblocks; candidate++) {
            if (candidate == b ||
                !(set[candidate / 64] & (UINT64_C(1) << (candidate % 64))))
                continue;
            size_t count = 0;
            const uint64_t *candidate_set = &sets[candidate * words];
            for (size_t w = 0; w < words; w++) {
#if defined(__GNUC__) || defined(__clang__)
                count += (size_t)__builtin_popcountll(candidate_set[w]);
#else
                uint64_t bits = candidate_set[w];
                while (bits) { bits &= bits - 1; count++; }
#endif
            }
            if (count > best_count) { best_count = count; join = candidate; }
        }
        if (join == SIZE_MAX) continue;
        summary->branch_join_candidates++;
        int simple = 1;
        for (size_t arm = 0; arm < 2; arm++) {
            size_t first = (size_t)blocks[b].successor[arm];
            if (first == join) continue;
            if (blocks[first].successor_count != 1 ||
                blocks[first].successor[0] != (int)join) {
                simple = 0;
                break;
            }
        }
        if (simple) {
            RecoveryIfRegion region;
            char mnemonic[32];
            memset(&region, 0, sizeof(region));
            region.header_block = (int)b;
            region.true_entry_block = blocks[b].successor[0];
            region.false_entry_block = blocks[b].successor[1];
            region.join_block = (int)join;
            region.condition_known = 0;
            /* The final instruction in a basic block determines its branch.
             * Successor zero is inserted from the explicit branch target and
             * successor one from fall-through in CFG construction above. */
            size_t end = (b + 1 < nblocks) ? block_start[b + 1] : instruction_count;
            if (end > block_start[b] &&
                recovery_instruction_mnemonic(&items[end - 1], mnemonic,
                                              sizeof(mnemonic)) == 0) {
                const char *inverse = recovery_inverse_jcc(mnemonic);
                if (inverse) {
                    snprintf(region.condition, sizeof(region.condition), "%.15s", mnemonic);
                    snprintf(region.inverse_condition, sizeof(region.inverse_condition), "%.15s", inverse);
                    region.condition_known = 1;
                }
            }
            summary->simple_diamond_candidates++;
            if (*region_count < nblocks) regions[(*region_count)++] = region;
            if (region.condition_known) {
                summary->structured_if_regions++;
                summary->regions_with_known_conditions++;
            } else {
                summary->regions_with_unknown_conditions++;
            }
        }
    }
    free(sets);
    free(next);
    return 0;
}

/* Build a conservative instruction CFG, then compute reachable blocks and
 * immediate dominators using the Cooper-Harvey-Kennedy RPO algorithm. A
 * retreating address edge is only a loop candidate; it is a natural-loop
 * back edge only when its destination dominates its source. */
static int recovery_analyze_cfg(const RecoveryInsn *items, size_t count,
                                RecoveryCFGSummary *summary) {
    unsigned char *leaders = NULL, *seen = NULL, *loop_headers = NULL;
    size_t *block_for_instruction = NULL, *block_start = NULL;
    RecoveryCFGBlock *blocks = NULL;
    RecoveryPhiNode *phis = NULL;
    RecoveryIfRegion *regions = NULL;
    size_t region_count = 0;
    size_t phi_slots = 0;
    int *postorder = NULL, *rpo = NULL, *rpo_index = NULL, *idom = NULL;
    int *dfs_nodes = NULL, *dfs_next = NULL;
    size_t nblocks = 0, npost = 0, nrpo = 0;
    int failed = 0;
    if (!summary) return -1;
    memset(summary, 0, sizeof(*summary));
    if (!count) return 0;
    if (count > (size_t)INT_MAX || count > SIZE_MAX / sizeof(*block_for_instruction))
        return -1;
    leaders = calloc(count, 1);
    regions = calloc(count, sizeof(*regions));
    block_for_instruction = malloc(count * sizeof(*block_for_instruction));
    block_start = malloc(count * sizeof(*block_start));
    if (!leaders || !regions || !block_for_instruction || !block_start) goto fail;
    leaders[0] = 1;
    for (size_t i = 0; i < count; i++) {
        char mnemonic[32];
        if (recovery_instruction_mnemonic(&items[i], mnemonic,
                                          sizeof(mnemonic)) != 0) goto fail;
        if (items[i].has_branch_target) {
            size_t target = recovery_find_address(items, count,
                                                   items[i].branch_target);
            if (target < count) leaders[target] = 1;
            else summary->unresolved_targets++;
        }
        if ((recovery_is_branch(mnemonic) || recovery_is_return(mnemonic)) &&
            i + 1 < count)
            leaders[i + 1] = 1;
    }
    for (size_t i = 0; i < count; i++) {
        if (leaders[i]) block_start[nblocks++] = i;
        block_for_instruction[i] = nblocks ? nblocks - 1 : 0;
    }
    summary->basic_blocks = nblocks;
    blocks = calloc(nblocks, sizeof(*blocks));
    if (!blocks) goto fail;

    for (size_t b = 0; b < nblocks; b++) {
        size_t end = b + 1 < nblocks ? block_start[b + 1] : count;
        size_t last = end - 1;
        char mnemonic[32];
        if (recovery_instruction_mnemonic(&items[last], mnemonic,
                                          sizeof(mnemonic)) != 0) goto fail;
        if (recovery_is_return(mnemonic)) continue;
        if (recovery_is_branch(mnemonic)) {
            if (items[last].has_branch_target) {
                size_t target = recovery_find_address(items, count,
                                                       items[last].branch_target);
                if (target < count && recovery_cfg_add_edge(
                        blocks, b, block_for_instruction[target]) != 0) goto fail;
            }
            if (recovery_is_conditional_branch(mnemonic)) {
                summary->conditional_branches++;
                if (end < count && recovery_cfg_add_edge(
                        blocks, b, block_for_instruction[end]) != 0) goto fail;
            }
        } else if (end < count && recovery_cfg_add_edge(
                       blocks, b, block_for_instruction[end]) != 0) goto fail;
    }
    for (size_t b = 0; b < nblocks; b++)
        summary->control_edges += blocks[b].successor_count;

    /* Iterative DFS avoids consuming the C call stack on generated binaries. */
    seen = calloc(nblocks, 1);
    postorder = malloc(nblocks * sizeof(*postorder));
    dfs_nodes = malloc(nblocks * sizeof(*dfs_nodes));
    dfs_next = calloc(nblocks, sizeof(*dfs_next));
    if (!seen || !postorder || !dfs_nodes || !dfs_next) goto fail;
    size_t depth = 0;
    dfs_nodes[depth++] = 0;
    seen[0] = 1;
    while (depth) {
        int node = dfs_nodes[depth - 1];
        if ((size_t)dfs_next[node] < blocks[node].successor_count) {
            int next = blocks[node].successor[dfs_next[node]++];
            if (!seen[next]) {
                seen[next] = 1;
                dfs_nodes[depth++] = next;
            }
        } else {
            postorder[npost++] = node;
            depth--;
        }
    }
    nrpo = npost;
    rpo = malloc(nrpo * sizeof(*rpo));
    rpo_index = malloc(nblocks * sizeof(*rpo_index));
    idom = malloc(nblocks * sizeof(*idom));
    loop_headers = calloc(nblocks, 1);
    if (!rpo || !rpo_index || !idom || !loop_headers) goto fail;
    for (size_t i = 0; i < nblocks; i++) {
        rpo_index[i] = -1;
        idom[i] = -1;
    }
    for (size_t i = 0; i < nrpo; i++) {
        rpo[i] = postorder[nrpo - 1 - i];
        rpo_index[rpo[i]] = (int)i;
    }
    idom[0] = 0;
    for (int changed = 1; changed;) {
        changed = 0;
        for (size_t ri = 1; ri < nrpo; ri++) {
            int block = rpo[ri], new_idom = -1;
            RecoveryCFGBlock *bb = &blocks[block];
            for (size_t pi = 0; pi < bb->predecessor_count; pi++) {
                int pred = bb->predecessors[pi];
                if (!seen[pred] || idom[pred] < 0) continue;
                new_idom = new_idom < 0 ? pred :
                    recovery_cfg_intersect(idom, rpo_index, pred, new_idom);
            }
            if (new_idom >= 0 && idom[block] != new_idom) {
                idom[block] = new_idom;
                changed = 1;
            }
        }
    }
    if (recovery_cfg_analyze_postdominators(blocks, seen, nblocks, items,
                                               block_start, count, summary,
                                               regions, &region_count) != 0)
        goto fail;
    /* Forward reaching-definitions fixed point over the CFG. Values are
     * instruction ids (>0), ENTRY (-2), UNDEF (-1), or stable phi ids (<-2).
     * Partial-register writes conservatively kill the whole x86 register. */
    {
        if (nblocks > (size_t)(INT_MAX - 3) / 16 ||
            nblocks > SIZE_MAX / (16 * sizeof(int))) goto fail;
        int *in_state = malloc(nblocks * 16 * sizeof(*in_state));
        int *out_state = malloc(nblocks * 16 * sizeof(*out_state));
        phi_slots = nblocks * 16;
        phis = calloc(phi_slots, sizeof(*phis));
        if (!in_state || !out_state || !phis) {
            free(in_state); free(out_state); goto fail;
        }
        for (size_t b = 0; b < nblocks * 16; b++)
            in_state[b] = out_state[b] = -1;
        for (int r = 0; r < 16; r++) in_state[r] = -2;
        for (size_t ii = 0; ii < count; ii++) {
            int reg;
            if (recovery_instruction_def(&items[ii], &reg))
                summary->register_definitions++;
        }
        int changed = 1;
        size_t iteration_limit = nblocks * 64 + 64;
        while (changed && summary->dataflow_iterations < iteration_limit) {
            changed = 0;
            summary->dataflow_iterations++;
            for (size_t b = 0; b < nblocks; b++) {
                if (!seen[b]) continue;
                int next_in[16];
                for (int r = 0; r < 16; r++) {
                    int value = b == 0 ? -2 : -1;
                    if (b != 0) {
                        for (size_t pi = 0; pi < blocks[b].predecessor_count; pi++) {
                            int pred = blocks[b].predecessors[pi];
                            if (!seen[pred]) continue;
                            int incoming = out_state[(size_t)pred * 16 + (size_t)r];
                            int phi = -3 - (int)(b * 16 + (size_t)r);
                            value = recovery_merge_value(value, incoming, phi);
                        }
                    }
                    next_in[r] = value;
                    if (in_state[b * 16 + (size_t)r] != value) {
                        in_state[b * 16 + (size_t)r] = value;
                        changed = 1;
                    }
                }
                int state[16];
                memcpy(state, next_in, sizeof(state));
                size_t end = b + 1 < nblocks ? block_start[b + 1] : count;
                for (size_t ii = block_start[b]; ii < end; ii++) {
                    int reg;
                    if (recovery_instruction_def(&items[ii], &reg))
                        state[reg] = (int)ii + 1;
                }
                for (int r = 0; r < 16; r++) {
                    size_t slot = b * 16 + (size_t)r;
                    if (out_state[slot] != state[r]) {
                        out_state[slot] = state[r];
                        changed = 1;
                    }
                }
            }
        }
        if (changed) {
            free(in_state); free(out_state); goto fail;
        }
        /* Count predecessor-labelled phi operands, then replay each block to
         * construct def-use statistics from its converged incoming state. */
        for (size_t b = 1; b < nblocks; b++) {
            if (!seen[b]) continue;
            for (int r = 0; r < 16; r++) {
                int first = -1, have_first = 0, distinct = 0;
                size_t incoming_count = 0;
                for (size_t pi = 0; pi < blocks[b].predecessor_count; pi++) {
                    int pred = blocks[b].predecessors[pi];
                    if (!seen[pred]) continue;
                    int value = out_state[(size_t)pred * 16 + (size_t)r];
                    incoming_count++;
                    if (value == -1) continue;
                    if (!have_first) { first = value; have_first = 1; }
                    else if (first != value) distinct = 1;
                }
                if (distinct) {
                    size_t slot = b * 16 + (size_t)r;
                    RecoveryPhiNode *phi = &phis[slot];
                    phi->operands = calloc(incoming_count ? incoming_count : 1,
                                           sizeof(*phi->operands));
                    if (!phi->operands) {
                        free(in_state); free(out_state); goto fail;
                    }
                    phi->block = (int)b;
                    phi->reg = r;
                    phi->value_id = -3 - (int)slot;
                    phi->present = 1;
                    for (size_t pi = 0; pi < blocks[b].predecessor_count; pi++) {
                        int pred = blocks[b].predecessors[pi];
                        if (!seen[pred]) continue;
                        RecoveryPhiOperand *operand =
                            &phi->operands[phi->operand_count++];
                        operand->predecessor_block = pred;
                        operand->reaching_definition =
                            out_state[(size_t)pred * 16 + (size_t)r];
                    }
                    summary->register_merge_candidates++;
                    summary->phi_nodes++;
                    summary->phi_incoming_operands += phi->operand_count;
                }
            }
        }
        /* Associate merge values with the true/false arms of a proven simple
         * diamond. The arm predecessor is either the header itself (empty arm)
         * or the sole one-block arm. A value is resolved only when both
         * predecessor-labelled inputs exist and neither is UNDEF. */
        for (size_t ri = 0; ri < region_count; ri++) {
            const RecoveryIfRegion *region = &regions[ri];
            int true_pred = region->true_entry_block == region->join_block
                ? region->header_block : region->true_entry_block;
            int false_pred = region->false_entry_block == region->join_block
                ? region->header_block : region->false_entry_block;
            if (region->join_block < 0 || (size_t)region->join_block >= nblocks)
                continue;
            for (int r = 0; r < 16; r++) {
                size_t slot = (size_t)region->join_block * 16 + (size_t)r;
                RecoveryPhiNode *phi = &phis[slot];
                if (!phi->present) continue;
                int true_value = -1, false_value = -1;
                int have_true = 0, have_false = 0;
                for (size_t oi = 0; oi < phi->operand_count; oi++) {
                    const RecoveryPhiOperand *operand = &phi->operands[oi];
                    if (operand->predecessor_block == true_pred) {
                        true_value = operand->reaching_definition;
                        have_true = 1;
                    }
                    if (operand->predecessor_block == false_pred) {
                        false_value = operand->reaching_definition;
                        have_false = 1;
                    }
                }
                if (!have_true && !have_false) continue;
                phi->branch_header = region->header_block;
                phi->true_definition = true_value;
                phi->false_definition = false_value;
                phi->branch_associated = 1;
                summary->branch_phi_nodes++;
                /* A join can have predecessors unrelated to this diamond
                 * (for example, an outer loop edge). Do not silently treat
                 * the two matching operands as the complete merge. The
                 * simple if-value case requires exactly the two arm edges,
                 * distinct predecessor blocks, and two defined inputs. */
                if (true_pred == false_pred ||
                    phi->operand_count != 2 || !have_true || !have_false) {
                    phi->branch_ambiguous = 1;
                    summary->branch_phi_values_ambiguous++;
                    summary->branch_phi_values_unresolved++;
                } else if (true_value == -1 || false_value == -1) {
                    summary->branch_phi_values_unresolved++;
                } else {
                    summary->branch_phi_values_resolved++;
                }
            }
        }
        RecoverySymbolicExpr *expressions = calloc(count ? count : 1, sizeof(*expressions));
        if (!expressions) { free(in_state); free(out_state); goto fail; }
        for (size_t b = 0; b < nblocks; b++) {
            if (!seen[b]) continue;
            int state[16];
            memcpy(state, &in_state[b * 16], sizeof(state));
            size_t end = b + 1 < nblocks ? block_start[b + 1] : count;
            for (size_t ii = block_start[b]; ii < end; ii++) {
                unsigned uses = recovery_instruction_uses(&items[ii]);
                RecoveryExprKind kind = recovery_symbolic_kind(&items[ii]);
                if (kind) {
                    RecoverySymbolicExpr *expr = &expressions[ii];
                    expr->instruction_index = ii;
                    expr->node_id = ii + 1;
                    expr->kind = kind;
                    expr->destination_register = -1;
                    expr->all_operands_resolved = 1;
                    int dst;
                    if (recovery_instruction_def(&items[ii], &dst)) {
                        expr->destination_register = dst;
                        RecoveryTypedOperand destination;
                        RecoveryTypedOperand parsed[4];
                        size_t parsed_count = recovery_parse_typed_operands(&items[ii], parsed);
                        if (parsed_count) destination = parsed[0];
                        else memset(&destination, 0, sizeof(destination));
                        expr->destination_width = destination.width;
                        expr->destination_zero_extends = destination.kind == REC_OPERAND_REGISTER && destination.width == 32;
                        expr->destination_partial_write = destination.kind == REC_OPERAND_REGISTER &&
                            (destination.width == 8 || destination.width == 16);
                        if (destination.width == 64) summary->register_writes_8++;
                        else if (destination.width == 16) summary->register_writes_16++;
                        else if (destination.width == 32) {
                            summary->register_writes_32++;
                            summary->zero_extending_32bit_writes++;
                        } else if (destination.width == 64) summary->register_writes_64++;
                        if (expr->destination_partial_write) summary->conservative_partial_register_writes++;
                    }
                    for (int r = 0; r < 16; r++) if (uses & (1u << r)) {
                        expr->reaching_definitions[expr->reaching_definition_count++] = state[r];
                        if (state[r] == -1) expr->all_operands_resolved = 0;
                    }
                    expr->typed_operand_count = recovery_parse_typed_operands(&items[ii], expr->typed_operands);
                    for (size_t oi=0; oi<expr->typed_operand_count; oi++) {
                        RecoveryTypedOperand *operand = &expr->typed_operands[oi];
                        operand->value_definition = -1;
                        operand->value_expression_node = 0;
                        operand->value_phi_id = 0;
                        operand->address_base_definition = -1;
                        operand->address_index_definition = -1;
                        if (operand->kind == REC_OPERAND_REGISTER && operand->reg >= 0) {
                            /* MOV/LEA destinations are writes, not input edges.
                             * Read-modify-write arithmetic destinations remain uses. */
                            if (oi == 0 && operand->reg == expr->destination_register &&
                                (kind == REC_EXPR_COPY || kind == REC_EXPR_ADDRESS))
                                continue;
                            operand->value_definition = state[operand->reg];
                            if (operand->value_definition > 0) {
                                /* Resolve after all blocks have materialized nodes:
                                 * loop back-edges can point to later instructions. */
                                operand->value_expression_node = operand->value_definition;
                                summary->linked_register_operand_definitions++;
                            } else if (operand->value_definition < -2) {
                                operand->value_phi_id = operand->value_definition;
                                summary->phi_expression_inputs++;
                            }
                        } else if (operand->kind == REC_OPERAND_MEMORY && operand->address_valid) {
                            if (operand->address_base >= 0) {
                                operand->address_base_definition = state[operand->address_base];
                                if (operand->address_base_definition > 0) {
                                    operand->address_base_expression_node = operand->address_base_definition;
                                    summary->linked_memory_address_registers++;
                                } else if (operand->address_base_definition < -2)
                                    summary->phi_expression_inputs++;
                            }
                            if (operand->address_index >= 0) {
                                operand->address_index_definition = state[operand->address_index];
                                if (operand->address_index_definition > 0) {
                                    operand->address_index_expression_node = operand->address_index_definition;
                                    summary->linked_memory_address_registers++;
                                } else if (operand->address_index_definition < -2)
                                    summary->phi_expression_inputs++;
                            }
                        }
                        switch(operand->kind) {
                            case REC_OPERAND_REGISTER: summary->typed_register_operands++; break;
                            case REC_OPERAND_IMMEDIATE: summary->typed_immediate_operands++; break;
                            case REC_OPERAND_MEMORY:
                                summary->typed_memory_operands++;
                                if (expr->typed_operands[oi].address_valid) summary->parsed_memory_addresses++;
                                else summary->unresolved_memory_addresses++;
                                break;
                            default: summary->unknown_symbolic_operands++; expr->all_operands_resolved=0; break;
                        }
                    }
                    summary->symbolic_expression_nodes++;
                    if (expr->all_operands_resolved)
                        summary->resolved_symbolic_expressions++;
                    if (kind == REC_EXPR_COMPARE || kind == REC_EXPR_TEST)
                        summary->symbolic_comparisons++;
                    if (kind == REC_EXPR_ADDRESS)
                        summary->symbolic_address_expressions++;
                }
                for (unsigned bits = uses; bits; bits &= bits - 1)
                    summary->register_reads++;
                for (int r = 0; r < 16; r++) if (uses & (1u << r)) {
                    int value = state[r];
                    if (value == -1) summary->unresolved_register_uses++;
                    else {
                        summary->resolved_register_uses++;
                        if (value < -2) {
                            summary->phi_register_uses++;
                            size_t phi_slot = (size_t)(-3 - value);
                            if (phi_slot < phi_slots && phis[phi_slot].present)
                                phis[phi_slot].use_count++;
                        }
                    }
                }
                int reg;
                if (recovery_instruction_def(&items[ii], &reg))
                    state[reg] = (int)ii + 1;
            }
        }
        /* Finalize expression edges only after every block has been visited.
         * A loop-carried definition may be in a later-address block, so an
         * eager lookup during the forward replay would miss its node. */
        for (size_t ii = 0; ii < count; ii++) {
            RecoverySymbolicExpr *expr = &expressions[ii];
            if (!expr->kind) continue;
            for (size_t oi = 0; oi < expr->typed_operand_count; oi++) {
                RecoveryTypedOperand *operand = &expr->typed_operands[oi];
                int *links[] = { &operand->value_expression_node,
                                 &operand->address_base_expression_node,
                                 &operand->address_index_expression_node };
                for (size_t li = 0; li < sizeof(links) / sizeof(links[0]); li++) {
                    if (*links[li] <= 0) continue;
                    size_t source_index = (size_t)*links[li] - 1;
                    if (source_index >= count || !expressions[source_index].kind)
                        *links[li] = 0;
                    else
                        summary->linked_expression_inputs++;
                }
            }
        }
        /* A separate forward dataflow tracks the latest complete flags
         * producer. State 0 means no predecessor information yet, -1 means
         * unknown/clobbered, -2 is the function-entry flags value, positive
         * values are defining instruction ids, and values below -2 are joins. */
        {
            int *flag_in = calloc(nblocks, sizeof(*flag_in));
            int *flag_out = calloc(nblocks, sizeof(*flag_out));
            int changed_flags = 1;
            size_t flag_limit = nblocks * 32 + 32;
            if (!flag_in || !flag_out) {
                free(flag_in); free(flag_out); free(expressions);
                free(in_state); free(out_state); goto fail;
            }
            flag_in[0] = -2;
            for (size_t ii = 0; ii < count; ii++) {
                if (recovery_flag_effect(&items[ii]) == 1)
                    summary->flag_definitions++;
                if (recovery_instruction_reads_flags(&items[ii]))
                    summary->flag_uses++;
            }
            while (changed_flags &&
                   summary->flag_dataflow_iterations < flag_limit) {
                changed_flags = 0;
                summary->flag_dataflow_iterations++;
                for (size_t b = 0; b < nblocks; b++) {
                    if (!seen[b]) continue;
                    int incoming = b == 0 ? -2 : 0;
                    if (b != 0) {
                        for (size_t pi = 0; pi < blocks[b].predecessor_count; pi++) {
                            int pred = blocks[b].predecessors[pi];
                            if (!seen[pred]) continue;
                            incoming = recovery_merge_flag_value(
                                incoming, flag_out[pred], -3 - (int)b);
                        }
                    }
                    if (flag_in[b] != incoming) {
                        flag_in[b] = incoming;
                        changed_flags = 1;
                    }
                    int state = incoming;
                    size_t end = b + 1 < nblocks ? block_start[b + 1] : count;
                    for (size_t ii = block_start[b]; ii < end; ii++) {
                        int effect = recovery_flag_effect(&items[ii]);
                        if (effect == 1) state = (int)ii + 1;
                        else if (effect < 0) state = -1;
                    }
                    if (flag_out[b] != state) {
                        flag_out[b] = state;
                        changed_flags = 1;
                    }
                }
            }
            if (changed_flags) {
                free(flag_in); free(flag_out); free(expressions);
                free(in_state); free(out_state); goto fail;
            }
            for (size_t b = 1; b < nblocks; b++)
                if (seen[b] && flag_in[b] < -2) summary->flag_phi_nodes++;
            for (size_t b = 0; b < nblocks; b++) {
                if (!seen[b]) continue;
                int state = flag_in[b];
                size_t end = b + 1 < nblocks ? block_start[b + 1] : count;
                for (size_t ii = block_start[b]; ii < end; ii++) {
                    if (recovery_instruction_reads_flags(&items[ii])) {
                        if (state == -1 || state == 0)
                            summary->unresolved_flag_uses++;
                        else {
                            summary->resolved_flag_uses++;
                            if (state < -2) summary->phi_flag_uses++;
                        }
                    }
                    int effect = recovery_flag_effect(&items[ii]);
                    if (effect == 1) state = (int)ii + 1;
                    else if (effect < 0) state = -1;
                }
            }
            free(flag_in); free(flag_out);

            /* Per-bit reaching definitions.  Undefined/clobbered bits become
             * unknown independently; unrelated flags remain available. */
            {
                size_t slots = nblocks * REC_FLAG_COUNT;
                int *bit_in = calloc(slots ? slots : 1, sizeof(*bit_in));
                int *bit_out = calloc(slots ? slots : 1, sizeof(*bit_out));
                int bit_changed = 1;
                size_t bit_limit = nblocks * 64 + 64;
                if (!bit_in || !bit_out) {
                    free(bit_in); free(bit_out); free(expressions);
                    free(in_state); free(out_state); goto fail;
                }
                for (int f = 0; f < REC_FLAG_COUNT; f++) bit_in[f] = -2;
                while (bit_changed && summary->flag_bit_dataflow_iterations < bit_limit) {
                    bit_changed = 0;
                    summary->flag_bit_dataflow_iterations++;
                    for (size_t b = 0; b < nblocks; b++) {
                        if (!seen[b]) continue;
                        int incoming[REC_FLAG_COUNT];
                        for (int f = 0; f < REC_FLAG_COUNT; f++) {
                            int value = b == 0 ? -2 : 0;
                            if (b != 0) for (size_t pi = 0; pi < blocks[b].predecessor_count; pi++) {
                                int pred = blocks[b].predecessors[pi];
                                if (!seen[pred]) continue;
                                value = recovery_merge_flag_value(value,
                                    bit_out[(size_t)pred * REC_FLAG_COUNT + (size_t)f],
                                    -3 - (int)(b * REC_FLAG_COUNT + (size_t)f));
                            }
                            incoming[f] = value;
                            size_t slot = b * REC_FLAG_COUNT + (size_t)f;
                            if (bit_in[slot] != value) { bit_in[slot] = value; bit_changed = 1; }
                        }
                        int state[REC_FLAG_COUNT];
                        memcpy(state, incoming, sizeof(state));
                        size_t end = b + 1 < nblocks ? block_start[b + 1] : count;
                        for (size_t ii = block_start[b]; ii < end; ii++) {
                            unsigned defs = recovery_flag_def_mask(&items[ii]);
                            unsigned kills = recovery_flag_clobber_mask(&items[ii]);
                            for (int f = 0; f < REC_FLAG_COUNT; f++) {
                                if (defs & REC_FLAG_BIT(f)) state[f] = (int)ii + 1;
                                else if (kills & REC_FLAG_BIT(f)) state[f] = -1;
                            }
                        }
                        for (int f = 0; f < REC_FLAG_COUNT; f++) {
                            size_t slot = b * REC_FLAG_COUNT + (size_t)f;
                            if (bit_out[slot] != state[f]) { bit_out[slot] = state[f]; bit_changed = 1; }
                        }
                    }
                }
                if (bit_changed) {
                    free(bit_in); free(bit_out); free(expressions);
                    free(in_state); free(out_state); goto fail;
                }
                for (size_t b = 1; b < nblocks; b++) if (seen[b])
                    for (int f = 0; f < REC_FLAG_COUNT; f++)
                        if (bit_in[b * REC_FLAG_COUNT + (size_t)f] < -2)
                            summary->flag_bit_phi_nodes++;
                for (size_t b = 0; b < nblocks; b++) {
                    if (!seen[b]) continue;
                    int state[REC_FLAG_COUNT];
                    memcpy(state, &bit_in[b * REC_FLAG_COUNT], sizeof(state));
                    size_t end = b + 1 < nblocks ? block_start[b + 1] : count;
                    for (size_t ii = block_start[b]; ii < end; ii++) {
                        unsigned uses = recovery_condition_flag_mask(&items[ii]);
                        char branch_mnemonic[32];
                        if (recovery_instruction_mnemonic(&items[ii], branch_mnemonic,
                                                          sizeof(branch_mnemonic)) == 0 &&
                            branch_mnemonic[0] == 'j' && strcmp(branch_mnemonic, "jmp") &&
                            strcmp(branch_mnemonic, "jmpq")) {
                            summary->branch_predicates++;
                            size_t producer_index = SIZE_MAX;
                            int source = recovery_branch_predicate_source(&items[ii], state,
                                                                          items, count,
                                                                          &producer_index);
                            if (source == 1) {
                                summary->compare_derived_branch_predicates++;
                                if (recovery_cmp_jcc_relation(&items[ii]))
                                    summary->cmp_branch_relations_recognized++;
                                else
                                    summary->cmp_branch_relations_unclassified++;
                                RecoveryTypedOperand predicate_operands[4];
                                size_t operand_count = recovery_parse_typed_operands(
                                    &items[producer_index], predicate_operands);
                                if (operand_count == 2 &&
                                    predicate_operands[0].kind != REC_OPERAND_UNKNOWN &&
                                    predicate_operands[1].kind != REC_OPERAND_UNKNOWN) {
                                    summary->cmp_predicates_with_typed_operands++;
                                } else summary->predicates_with_incomplete_operands++;
                                for (size_t ri = 0; ri < region_count; ri++) {
                                    size_t header_end = (size_t)regions[ri].header_block + 1 < nblocks
                                        ? block_start[(size_t)regions[ri].header_block + 1] : count;
                                    if (header_end && header_end - 1 == ii) {
                                        regions[ri].branch_instruction_index = ii;
                                        regions[ri].producer_instruction_index = producer_index;
                                        regions[ri].predicate_kind = (unsigned)recovery_cmp_jcc_relation(&items[ii]);
                                        regions[ri].predicate_operand_count = operand_count;
                                        memcpy(regions[ri].predicate_operands, predicate_operands,
                                               operand_count * sizeof(predicate_operands[0]));
                                        regions[ri].predicate_operands_valid = operand_count == 2 &&
                                            predicate_operands[0].kind != REC_OPERAND_UNKNOWN &&
                                            predicate_operands[1].kind != REC_OPERAND_UNKNOWN;
                                    }
                                }
                            } else if (source == 2) {
                                summary->test_derived_branch_predicates++;
                                RecoveryTypedOperand predicate_operands[4];
                                size_t operand_count = recovery_parse_typed_operands(
                                    &items[producer_index], predicate_operands);
                                if (operand_count == 2 &&
                                    predicate_operands[0].kind != REC_OPERAND_UNKNOWN &&
                                    predicate_operands[1].kind != REC_OPERAND_UNKNOWN)
                                    summary->test_predicates_with_typed_operands++;
                                else summary->predicates_with_incomplete_operands++;
                            }
                            else if (source == -2) summary->phi_dependent_branch_predicates++;
                            else summary->unresolved_branch_predicates++;
                        }
                        for (int f = 0; f < REC_FLAG_COUNT; f++) if (uses & REC_FLAG_BIT(f)) {
                            summary->flag_bit_uses++;
                            if (state[f] == -1 || state[f] == 0) {
                                summary->unresolved_flag_bit_uses++;
                                if (f == REC_FLAG_CF) summary->unresolved_cf_uses++;
                            } else {
                                summary->resolved_flag_bit_uses++;
                                if (f == REC_FLAG_CF) summary->resolved_cf_uses++;
                            }
                        }
                        unsigned defs = recovery_flag_def_mask(&items[ii]);
                        unsigned kills = recovery_flag_clobber_mask(&items[ii]);
                        for (int f = 0; f < REC_FLAG_COUNT; f++) {
                            if (defs & REC_FLAG_BIT(f)) {
                                state[f] = (int)ii + 1;
                                summary->flag_bit_definitions++;
                            } else if (kills & REC_FLAG_BIT(f)) state[f] = -1;
                        }
                    }
                }
                free(bit_in); free(bit_out);
            }
        }
        free(expressions);
        free(in_state); free(out_state);
    }
    summary->reachable_blocks = nrpo;
    for (size_t from = 0; from < nblocks; from++) {
        for (size_t si = 0; si < blocks[from].successor_count; si++) {
            int to = blocks[from].successor[si];
            if ((size_t)to <= from) summary->back_edges++;
            if (!seen[from] || !seen[to]) continue;
            int runner = (int)from;
            while (runner != idom[runner] && runner != to)
                runner = idom[runner];
            if (runner == to) {
                summary->natural_loop_back_edges++;
                if (!loop_headers[to]) {
                    loop_headers[to] = 1;
                    summary->natural_loops++;
                }
            }
        }
    }
    goto done;
fail:
    failed = 1;
done:
    if (blocks) for (size_t i = 0; i < nblocks; i++) free(blocks[i].predecessors);
    if (phis) for (size_t i = 0; i < phi_slots; i++) free(phis[i].operands);
    free(phis);
    free(regions);
    free(leaders); free(block_for_instruction); free(block_start); free(blocks);
    free(seen); free(postorder); free(rpo); free(rpo_index); free(idom);
    free(dfs_nodes); free(dfs_next); free(loop_headers);
    return failed ? -1 : 0;
}

/* The initial argument model is specifically the x86-64 System V ABI. */
static int recovery_is_sysv_elf64(const char *path) {
    unsigned char header[20];
    FILE *in = fopen(path, "rb");
    size_t n;
    if (!in) return 0;
    n = fread(header, 1, sizeof(header), in);
    fclose(in);
    return n == sizeof(header) && header[0] == 0x7f && header[1] == 'E' &&
           header[2] == 'L' && header[3] == 'F' && header[4] == 2 &&
           header[5] == 1 && header[18] == 0x3e && header[19] == 0;
}
static int recovery_lifter_abi_supported;

/* A deliberately conservative x86-64 SysV lifter for straight-line integer
 * functions. Unsupported instructions keep the whole function out of source. */
static int recovery_xreg(const char *s) {
    if (!strcmp(s, "ah")) return 0;
    if (!strcmp(s, "bh")) return 1;
    if (!strcmp(s, "ch")) return 2;
    if (!strcmp(s, "dh")) return 3;
    static const char *names[] = {"rax","rbx","rcx","rdx","rsi","rdi","rbp","rsp","r8","r9","r10","r11","r12","r13","r14","r15"};
    static const char *alias[][3] = {{"eax","ax","al"},{"ebx","bx","bl"},{"ecx","cx","cl"},{"edx","dx","dl"},{"esi","si","sil"},{"edi","di","dil"},{"ebp","bp","bpl"},{"esp","sp","spl"},{"r8d","r8w","r8b"},{"r9d","r9w","r9b"},{"r10d","r10w","r10b"},{"r11d","r11w","r11b"},{"r12d","r12w","r12b"},{"r13d","r13w","r13b"},{"r14d","r14w","r14b"},{"r15d","r15w","r15b"}};
    for (int i=0;i<16;i++) { if (!strcmp(s,names[i])) return i; for(int j=0;j<3;j++) if(!strcmp(s,alias[i][j])) return i; }
    return -1;
}
static void recovery_strip(char *s) { size_t n=strlen(s); while(n&&isspace((unsigned char)s[n-1])) s[--n]=0; while(*s&&isspace((unsigned char)*s)) memmove(s,s+1,strlen(s)); }
static int recovery_xreg64(const char *s) {
    static const char *const names[] = {"rax","rbx","rcx","rdx","rsi","rdi","rbp","rsp","r8","r9","r10","r11","r12","r13","r14","r15"};
    for (int i=0;i<16;i++) if (!strcmp(s,names[i])) return i;
    return -1;
}
static void recovery_mark_input(int reg, const int input_regs[16], int *used) {
    static const int argument_slot[16] = {-1, -1, -1, 2, 1, 0, -1, -1, 4, 5, -1, -1, -1, -1, -1, -1};
    if (reg >= 0 && reg < 16 && input_regs[reg] && argument_slot[reg] >= 0)
        *used |= 1 << argument_slot[reg];
}
static int recovery_atom(const char *s,char *out,size_t cap,char regs[16][512],int *used,const int input_regs[16]) {
    char b[128],*e; long long v; int r;
    if (strlen(s) >= sizeof(b)) return -1;
    strcpy(b, s);
    recovery_strip(b);
    r = recovery_xreg(b);
    if(r>=0) { if(recovery_xreg64(b)<0 || !regs[r][0]) return -1; recovery_mark_input(r, input_regs, used); return snprintf(out,cap,"%s",regs[r])<(int)cap?0:-1; }
    errno=0; v=strtoll(b,&e,0); if(b[0]&&e!=b&&!*e&&!errno) return snprintf(out,cap,"%lld",v)<(int)cap?0:-1; return -1;
}
static int recovery_lea_expression(const char *operand, char *out, size_t cap,
                                  char regs[16][512], int *used, const int input_regs[16]) {
    char inner[256], result[512] = "";
    const char *open = strchr(operand, '['), *close = strrchr(operand, ']');
    const char *p;
    if (!open || !close || close <= open || (size_t)(close - open - 1) >= sizeof(inner)) return -1;
    memcpy(inner, open + 1, (size_t)(close - open - 1));
    inner[close - open - 1] = 0;
    p = inner;
    while (*p) {
        char sign = '+';
        char term[128], value[512], *star;
        size_t n = 0;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '+' || *p == '-') sign = *p++;
        while (*p && *p != '+' && *p != '-') {
            if (n + 1 >= sizeof(term)) return -1;
            term[n++] = *p++;
        }
        term[n] = 0;
        recovery_strip(term);
        if (!term[0]) continue;
        if (result[0]) {
            char *zero_end;
            long long zero_value;
            errno = 0;
            zero_value = strtoll(term, &zero_end, 0);
            if (zero_end != term && *zero_end == 0 && !errno && zero_value == 0) continue;
        }
        star = strchr(term, '*');
        if (star) {
            char scale[32], base[128];
            *star++ = 0;
            if (strlen(star) >= sizeof(scale) || strlen(term) >= sizeof(base)) return -1;
            strcpy(scale, star); strcpy(base, term);
            recovery_strip(scale); recovery_strip(base);
            if (recovery_atom(base, value, sizeof(value), regs, used, input_regs) != 0) return -1;
            if (strcmp(scale, "1") != 0) {
                char scaled[512];
                if (snprintf(scaled, sizeof(scaled), "(%s * %s)", value, scale) >= (int)sizeof(scaled)) return -1;
                strcpy(value, scaled);
            }
        } else if (recovery_atom(term, value, sizeof(value), regs, used, input_regs) != 0) return -1;
        if (!result[0]) {
            if (sign == '-') {
                if (snprintf(result, sizeof(result), "(-%s)", value) >= (int)sizeof(result)) return -1;
            } else if (snprintf(result, sizeof(result), "%s", value) >= (int)sizeof(result)) return -1;
        } else {
            char combined[512];
            if (snprintf(combined, sizeof(combined), "(%s %c %s)", result, sign, value) >= (int)sizeof(combined)) return -1;
            strcpy(result, combined);
        }
    }
    if (!result[0]) return -1;
    return snprintf(out, cap, "%s", result) < (int)cap ? 0 : -1;
}

static int recovery_expression_has_constant(const char *expression) {
    for (size_t i = 0; expression[i]; i++) {
        if (isdigit((unsigned char)expression[i]) &&
            (i == 0 || (!isalnum((unsigned char)expression[i - 1]) &&
                       expression[i - 1] != '_')))
            return 1;
    }
    return 0;
}

static const char *recovery_expression_comment(const char *expression) {
    size_t n = strlen(expression);
    if (strstr(expression, "(if ") != NULL)
        return "Selects a result according to a signed comparison.";
    int depth = 0;
    int has_constant = recovery_expression_has_constant(expression);
    for (size_t i = 0; i < n; i++) {
        if (expression[i] == '(') depth++;
        else if (expression[i] == ')') depth--;
        else if (depth == 1) {
            if (i + 2 < n && expression[i] == '<' && expression[i + 1] == '<')
                return "Shifts the input value toward higher-order bits.";
            if (i + 2 < n && expression[i] == '>' && expression[i + 1] == '>' &&
                expression[i + 2] == '>')
                return "Shifts the input value right while filling with zero bits.";
            if (i + 1 < n && expression[i] == '>' && expression[i + 1] == '>')
                return "Shifts the input value right while preserving its sign.";
            if (expression[i] == '+')
                return has_constant ? "Adds the input values and a constant offset." :
                                      "Adds the input values.";
            if (expression[i] == '-')
                return has_constant ? "Subtracts a constant adjustment from the input value." :
                                      "Subtracts the right input value from the left input value.";
            if (expression[i] == '*')
                return has_constant ? "Scales the input value by a constant factor." :
                                      "Multiplies the input values.";
            if (expression[i] == '&')
                return has_constant ? "Applies a bitwise mask to the input value." :
                                      "Computes the bitwise AND of the input values.";
            if (expression[i] == '$') return "Computes the bitwise OR of the input values.";
            if (expression[i] == '^') return "Computes the bitwise exclusive OR of the input values.";
        }
    }
    return "Returns the computed integer value.";
}

static int recovery_register_bits(const char *name) {
    static const char *const bits8[] = {
        "al", "bl", "cl", "dl", "sil", "dil", "bpl", "spl",
        "r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"
    };
    static const char *const bits16[] = {
        "ax", "bx", "cx", "dx", "si", "di", "bp", "sp",
        "r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"
    };
    static const char *const bits32[] = {
        "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp", "esp",
        "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"
    };
    for (size_t i = 0; i < 16; i++) {
        if (!strcmp(name, bits8[i])) return 8;
        if (!strcmp(name, bits16[i])) return 16;
        if (!strcmp(name, bits32[i])) return 32;
    }
    return recovery_xreg64(name) >= 0 ? 64 : 0;
}

static int recovery_stack_slot(const char *operand, long long *offset) {
    char inner[192], *p, *end;
    const char *open = strchr(operand, '['), *close = strrchr(operand, ']');
    long long displacement;
    if (!open || !close || close <= open ||
        (size_t)(close - open - 1) >= sizeof(inner)) return 0;
    memcpy(inner, open + 1, (size_t)(close - open - 1));
    inner[close - open - 1] = 0;
    p = inner;
    while (isspace((unsigned char)*p)) p++;
    if (strncmp(p, "rbp", 3) != 0) return 0;
    p += 3;
    while (isspace((unsigned char)*p)) p++;
    if (!*p) { *offset = 0; return 1; }
    if (*p != '+' && *p != '-') return 0;
    {
        int sign = *p++ == '-' ? -1 : 1;
        while (isspace((unsigned char)*p)) p++;
        errno = 0;
        displacement = strtoll(p, &end, 0);
        if (end == p || errno) return 0;
        while (isspace((unsigned char)*end)) end++;
        if (*end) return 0;
        if ((sign < 0 && displacement == LLONG_MIN) ||
            (sign > 0 && displacement == LLONG_MIN)) return 0;
        *offset = sign * displacement;
    }
    return 1;
}

/* 32-bit register reads are safe here because x86-64 zero-extends writes to
 * the corresponding 64-bit register. The caller applies the same mask when
 * a 32-bit destination is written, preserving unsigned integer semantics. */
static int recovery_atom_u32(const char *operand, char *out, size_t cap,
                             char regs[16][512], int *used,
                             const int input_regs[16]) {
    char b[128], *end;
    int reg;
    if (strlen(operand) >= sizeof(b)) return -1;
    strcpy(b, operand);
    recovery_strip(b);
    reg = recovery_xreg(b);
    if (reg >= 0 && recovery_register_bits(b) == 32 && regs[reg][0]) {
        recovery_mark_input(reg, input_regs, used);
        return snprintf(out, cap, "%s", regs[reg]) < (int)cap ? 0 : -1;
    }
    errno = 0;
    {
        unsigned long long value = strtoull(b, &end, 0);
        if (b[0] && end != b && !*end && !errno && value <= 0xffffffffULL)
            return snprintf(out, cap, "%s", b) < (int)cap ? 0 : -1;
    }
    return -1;
}

static int recovery_lift_simple(const char *path,const char *name,const RecoveryInsn *items,size_t count) {
    char r[16][512]={{0}}, result[512]="", condition[512]="";
    struct { long long offset; unsigned width; char value[512]; int initialized; } slots[32] = {{0}};
    size_t slot_count = 0;
    long long frame_bytes = 0;
    int frame_ready = 0, input_regs[16]={0}; int used=0,ret=0;
    if (!recovery_lifter_abi_supported) return 0;
    strcpy(r[5], "a"); strcpy(r[4], "b"); strcpy(r[3], "c");
    strcpy(r[2], "d"); strcpy(r[8], "e"); strcpy(r[9], "f");
    input_regs[5]=input_regs[4]=input_regs[3]=input_regs[2]=input_regs[8]=input_regs[9]=1;
    for(size_t i=0;i<count;i++) {
        char b[2048],mn[24],a[256]="",z[256]="",v[512],w[512],e[512]; char *p,*comma; int d;
        snprintf(b,sizeof(b),"%s",items[i].text); p=b; while(*p&&!isspace((unsigned char)*p))p++; if((size_t)(p-b)>=sizeof(mn))return 0; memcpy(mn,b,p-b);mn[p-b]=0; while(*p&&isspace((unsigned char)*p))p++;
        comma=strchr(p,','); if(comma){*comma++=0;if(strlen(p)>=sizeof(a)||strlen(comma)>=sizeof(z))return 0;strcpy(a,p);strcpy(z,comma);recovery_strip(a);recovery_strip(z);} else if(*p){if(strlen(p)>=sizeof(a))return 0;strcpy(a,p);}
        if(!strcmp(mn,"ret")||!strcmp(mn,"retq")){if(!r[0][0])return 0;snprintf(result,sizeof(result),"%s",r[0]);ret=1;break;}
        /* Track a signed comparison for a following conditional move. The
         * disassembler is configured for Intel operand order: cmp left,right
         * computes left-right for the condition flags. */
        if ((!strcmp(mn,"cmp") || !strcmp(mn,"cmpq")) && comma) {
            if (recovery_atom(a, v, sizeof(v), r, &used, input_regs) != 0 ||
                recovery_atom(z, w, sizeof(w), r, &used, input_regs) != 0)
                return 0;
            /* Finish after the comparison operator is selected by cmovcc. */
            if (snprintf(condition, sizeof(condition), "%s|%s", v, w) >= (int)sizeof(condition))
                return 0;
            continue;
        }
        if (!strncmp(mn, "cmov", 4) && comma) {
            const char *op = NULL;
            char *separator = strchr(condition, '|');
            char lhs[256], rhs[256], selected[512];
            if (!separator) return 0;
            *separator = 0;
            if (snprintf(lhs, sizeof(lhs), "%s", condition) >= (int)sizeof(lhs) ||
                snprintf(rhs, sizeof(rhs), "%s", separator + 1) >= (int)sizeof(rhs))
                return 0;
            if (!strcmp(mn,"cmove") || !strcmp(mn,"cmovz")) op = "==";
            else if (!strcmp(mn,"cmovne") || !strcmp(mn,"cmovnz")) op = "!=";
            else if (!strcmp(mn,"cmovg") || !strcmp(mn,"cmovnle")) op = ">";
            else if (!strcmp(mn,"cmovge") || !strcmp(mn,"cmovnl")) op = ">=";
            else if (!strcmp(mn,"cmovl") || !strcmp(mn,"cmovnge")) op = "<";
            else if (!strcmp(mn,"cmovle") || !strcmp(mn,"cmovng")) op = "<=";
            else return 0;
            d = recovery_xreg64(a);
            if (d < 0 || !r[d][0] || recovery_atom(z, v, sizeof(v), r, &used, input_regs) != 0)
                return 0;
            recovery_mark_input(d, input_regs, &used);
            if (snprintf(selected, sizeof(selected),
                         "(if (%s %s %s) { %s } else { %s })",
                         lhs, op, rhs, v, r[d]) >= (int)sizeof(selected) ||
                snprintf(r[d], sizeof(r[d]), "%s", selected) >= (int)sizeof(r[d]))
                return 0;
            input_regs[d] = 0;
            condition[0] = 0;
            continue;
        }
        if(!strcmp(mn,"nop")||!strcmp(mn,"nopl")||!strcmp(mn,"nopw")||!strcmp(mn,"endbr64"))continue;
        if ((!strcmp(mn,"push") || !strcmp(mn,"pushq")) && !strcmp(a,"rbp")) continue;
        if ((!strcmp(mn,"pop") || !strcmp(mn,"popq")) && !strcmp(a,"rbp")) continue;
        if ((!strcmp(mn,"leave") || !strcmp(mn,"leaveq")) && frame_ready) continue;
        if ((!strcmp(mn,"mov") || !strcmp(mn,"movq")) && comma &&
            !strcmp(a,"rbp") && !strcmp(z,"rsp")) { frame_ready = 1; continue; }
        if ((!strcmp(mn,"sub") || !strcmp(mn,"subq")) && comma &&
            !strcmp(a,"rsp") && frame_ready) {
            long long amount;
            errno = 0; amount = strtoll(z, &p, 0);
            if (errno || p == z || *p || amount <= 0 || amount > 1048576 ||
                frame_bytes != 0) return 0;
            frame_bytes = amount;
            continue;
        }
        if ((!strcmp(mn,"add") || !strcmp(mn,"addq")) && comma &&
            !strcmp(a,"rsp") && frame_ready) {
            long long amount;
            errno = 0; amount = strtoll(z, &p, 0);
            if (errno || p == z || *p || amount <= 0 ||
                amount > frame_bytes) return 0;
            frame_bytes -= amount;
            continue;
        }
        if ((!strcmp(mn,"mov") || !strcmp(mn,"movq")) && comma) {
            long long offset;
            if (strchr(a, '[') || strchr(z, '[')) {
                const char *memory = strchr(a, '[') ? a : z;
                unsigned width = recovery_memory_width(memory);
                if (!frame_ready || (width != 32 && width != 64) ||
                    !recovery_stack_slot(memory, &offset) ||
                    offset > -(long long)(width / 8) ||
                    (frame_bytes ? offset < -frame_bytes : offset < -128) ||
                    (offset % (long long)(width / 8)) != 0)
                    return 0;
                if (strchr(a, '[')) {
                    if ((width == 64 ? recovery_atom(z,v,sizeof(v),r,&used,input_regs) :
                         recovery_atom_u32(z,v,sizeof(v),r,&used,input_regs)) != 0) return 0;
                    if (width == 32) {
                        char masked[512];
                        if (snprintf(masked, sizeof(masked), "(%s & 4294967295)", v) >= (int)sizeof(masked)) return 0;
                        strcpy(v, masked);
                    }
                    size_t si;
                    for (si=0; si<slot_count && slots[si].offset!=offset; si++);
                    if (si==slot_count) {
                        if (slot_count>=sizeof(slots)/sizeof(slots[0])) return 0;
                        for (size_t other = 0; other < slot_count; other++) {
                            long long other_end = slots[other].offset + (long long)(slots[other].width / 8);
                            long long this_end = offset + (long long)(width / 8);
                            if (offset < other_end && slots[other].offset < this_end)
                                return 0;
                        }
                        slots[slot_count].offset=offset; slot_count++;
                    }
                    if (slots[si].width && slots[si].width != width) return 0;
                    slots[si].width = width;
                    snprintf(slots[si].value,sizeof(slots[si].value),"%s",v);
                    slots[si].initialized=1;
                } else {
                    size_t si;
                    for (si=0; si<slot_count && slots[si].offset!=offset; si++);
                    if (si==slot_count || !slots[si].initialized || slots[si].width != width) return 0;
                    d = width == 64 ? recovery_xreg64(a) :
                        (recovery_register_bits(a) == 32 ? recovery_xreg(a) : -1);
                    if(d<0) return 0;
                    snprintf(r[d],sizeof(r[d]),"%s",slots[si].value);
                    input_regs[d]=0;
                }
                continue;
            }
            d=recovery_xreg64(a);if(d<0||recovery_atom(z,v,sizeof(v),r,&used,input_regs))return 0;snprintf(r[d],sizeof(r[d]),"%s",v);input_regs[d]=0;continue;
        }
        /* MOVSXD sign-extends a 32-bit source into a 64-bit destination.
         * Preserve the signed interpretation explicitly: the stack slot is
         * stored as an unsigned bit-pattern, then reinterpreted as Int32
         * before widening to Int64. */
        if ((!strcmp(mn, "movsxd") || !strcmp(mn, "movslq")) && comma) {
            char signed_value[512];
            d = recovery_xreg64(a);
            if (d < 0) return 0;
            if (strchr(z, '[')) {
                long long offset;
                size_t si;
                unsigned width = recovery_memory_width(z);
                if (!frame_ready || width != 32 ||
                    !recovery_stack_slot(z, &offset) ||
                    offset > -4 || (frame_bytes ? offset < -frame_bytes : offset < -128) ||
                    (offset % 4) != 0) return 0;
                for (si = 0; si < slot_count && slots[si].offset != offset; si++);
                if (si == slot_count || !slots[si].initialized || slots[si].width != 32)
                    return 0;
                if (snprintf(signed_value, sizeof(signed_value), "%s",
                             slots[si].value) >= (int)sizeof(signed_value)) return 0;
            } else {
                int source = recovery_xreg(z);
                if (source < 0 || recovery_register_bits(z) != 32 || !r[source][0])
                    return 0;
                recovery_mark_input(source, input_regs, &used);
                if (snprintf(signed_value, sizeof(signed_value), "%s",
                             r[source]) >= (int)sizeof(signed_value)) return 0;
            }
            if (snprintf(r[d], sizeof(r[d]), "((%s as Int32) as Int64)",
                         signed_value) >= (int)sizeof(r[d])) return 0;
            input_regs[d] = 0;
            continue;
        }
        /* Zero-extension from a narrower integer register is a mask in the
         * recovered Int64 expression model. */
        if ((!strcmp(mn, "movzx") || !strcmp(mn, "movzb") ||
             !strcmp(mn, "movzw")) && comma) {
            int source = recovery_xreg(z);
            int source_bits = recovery_register_bits(z);
            d = recovery_xreg(a);
            if (d < 0 || source < 0 || source_bits == 0 ||
                source_bits >= 64 || !r[source][0]) return 0;
            recovery_mark_input(source, input_regs, &used);
            snprintf(v, sizeof(v), "%s", r[source]);
            if (snprintf(r[d], sizeof(r[d]), "(%s & %llu)", v,
                         source_bits == 8 ? 255ULL :
                         source_bits == 16 ? 65535ULL : 4294967295ULL) >=
                (int)sizeof(r[d])) return 0;
            input_regs[d] = 0;
            continue;
        }
        if (comma && strchr(a, '[') &&
            (!strcmp(mn,"add") || !strcmp(mn,"addq") ||
             !strcmp(mn,"sub") || !strcmp(mn,"subq") ||
             !strcmp(mn,"and") || !strcmp(mn,"andq") ||
             !strcmp(mn,"or") || !strcmp(mn,"orq") ||
             !strcmp(mn,"shl") || !strcmp(mn,"shlq") ||
             !strcmp(mn,"shr") || !strcmp(mn,"shrq") ||
             !strcmp(mn,"sar") || !strcmp(mn,"sarq") ||
             !strcmp(mn,"xor") || !strcmp(mn,"xorq"))) {
            long long offset;
            size_t si;
            const char *op;
            unsigned width = recovery_memory_width(a);
            if (!frame_ready || (width != 32 && width != 64) ||
                !recovery_stack_slot(a, &offset) || offset > -(long long)(width / 8) ||
                (frame_bytes ? offset < -frame_bytes : offset < -128) ||
                (offset % (long long)(width / 8)) != 0) return 0;
            for (si=0; si<slot_count && slots[si].offset!=offset; si++);
            if (si==slot_count || !slots[si].initialized || slots[si].width != width ||
                (width == 64 ? recovery_atom(z,w,sizeof(w),r,&used,input_regs) :
                 recovery_atom_u32(z,w,sizeof(w),r,&used,input_regs))) return 0;
            if (!strncmp(mn,"add",3)) op = "+";
            else if (!strncmp(mn,"sub",3)) op = "-";
            else if (!strncmp(mn,"imul",4)) op = "*";
            else if (!strncmp(mn,"and",3)) op = "&";
            else if (!strncmp(mn,"or",2)) op = "$";
            else if (!strncmp(mn,"shl",3)) op = "<<";
            else if (!strncmp(mn,"shr",3)) op = ">>>";
            else if (!strncmp(mn,"sar",3)) op = ">>";
            else op = "^";
            if (snprintf(e,sizeof(e),"(%s %s %s)",slots[si].value,op,w) >=
                (int)sizeof(e)) return 0;
            if (width == 32) {
                char masked[512];
                if (snprintf(masked, sizeof(masked), "(%s & 4294967295)", e) >= (int)sizeof(masked)) return 0;
                strcpy(e, masked);
            }
            snprintf(slots[si].value,sizeof(slots[si].value),"%s",e);
            condition[0]=0;
            continue;
        }
        if (strchr(a, '[') && (!strcmp(mn,"inc") || !strcmp(mn,"incq") ||
                               !strcmp(mn,"dec") || !strcmp(mn,"decq"))) {
            long long offset;
            size_t si;
            unsigned width = recovery_memory_width(a);
            if (!frame_ready || (width != 32 && width != 64) ||
                !recovery_stack_slot(a, &offset) || offset > -(long long)(width / 8) ||
                (frame_bytes ? offset < -frame_bytes : offset < -128) ||
                (offset % (long long)(width / 8)) != 0) return 0;
            for (si=0; si<slot_count && slots[si].offset!=offset; si++);
            if (si==slot_count || !slots[si].initialized || slots[si].width != width) return 0;
            if (snprintf(e,sizeof(e),"(%s %s 1)",slots[si].value,
                         mn[0]=='i'?"+":"-") >= (int)sizeof(e)) return 0;
            if (width == 32) {
                char masked[512];
                if (snprintf(masked,sizeof(masked),"(%s & 4294967295)",e) >= (int)sizeof(masked)) return 0;
                strcpy(e,masked);
            }
            snprintf(slots[si].value,sizeof(slots[si].value),"%s",e);
            condition[0]=0;
            continue;
        }
        if (comma && recovery_register_bits(a) == 32 &&
            (!strcmp(mn,"add") || !strcmp(mn,"sub") ||
             !strcmp(mn,"imul") || !strcmp(mn,"and") ||
             !strcmp(mn,"or") || !strcmp(mn,"shl") ||
             !strcmp(mn,"shr") || !strcmp(mn,"sar"))) {
            const char *op;
            d = recovery_xreg(a);
            if (d < 0 || !r[d][0] ||
                recovery_atom_u32(z,w,sizeof(w),r,&used,input_regs) != 0) return 0;
            recovery_mark_input(d, input_regs, &used);
            if (!strcmp(mn,"add")) op = "+";
            else if (!strcmp(mn,"sub")) op = "-";
            else if (!strcmp(mn,"imul")) op = "*";
            else if (!strcmp(mn,"and")) op = "&";
            else if (!strcmp(mn,"or")) op = "$";
            else if (!strcmp(mn,"shl")) op = "<<";
            else if (!strcmp(mn,"shr")) op = ">>>";
            else op = ">>";
            if (snprintf(e,sizeof(e),"((%s %s %s) & 4294967295)",r[d],op,w) >= (int)sizeof(e)) return 0;
            snprintf(r[d],sizeof(r[d]),"%s",e);
            input_regs[d]=0; condition[0]=0; continue;
        }
        if((!strcmp(mn,"add")||!strcmp(mn,"addq")||!strcmp(mn,"sub")||!strcmp(mn,"subq")||!strcmp(mn,"imul")||!strcmp(mn,"imulq")||!strcmp(mn,"and")||!strcmp(mn,"andq")||!strcmp(mn,"or")||!strcmp(mn,"orq")||!strcmp(mn,"shl")||!strcmp(mn,"shlq")||!strcmp(mn,"shr")||!strcmp(mn,"shrq")||!strcmp(mn,"sar")||!strcmp(mn,"sarq"))&&comma){
            const char *op;
            d=recovery_xreg64(a);
            if(d<0||!r[d][0]||recovery_atom(z,w,sizeof(w),r,&used,input_regs))return 0;
            recovery_mark_input(d, input_regs, &used);
            if(!strncmp(mn,"add",3))op="+";else if(!strncmp(mn,"sub",3))op="-";else if(!strncmp(mn,"imul",4))op="*";else if(!strncmp(mn,"and",3))op="&";else if(!strncmp(mn,"or",2))op="$";else if(!strncmp(mn,"shl",3))op="<<";else if(!strncmp(mn,"shr",3))op=">>>";else op=">>";
            if(snprintf(e,sizeof(e),"(%s %s %s)",r[d],op,w)>=(int)sizeof(e))return 0;
            snprintf(r[d],sizeof(r[d]),"%s",e);input_regs[d]=0;condition[0]=0;continue;
        }
        if((!strcmp(mn,"inc")||!strcmp(mn,"incq")||!strcmp(mn,"dec")||!strcmp(mn,"decq"))){
            d=recovery_xreg64(a);if(d<0||!r[d][0])return 0;
            recovery_mark_input(d, input_regs, &used);
            if(snprintf(e,sizeof(e),"(%s %s 1)",r[d],mn[0]=='i'?"+":"-")>=(int)sizeof(e))return 0;
            snprintf(r[d],sizeof(r[d]),"%s",e);input_regs[d]=0;condition[0]=0;continue;
        }
        if((!strcmp(mn,"xor")||!strcmp(mn,"xorq")||!strcmp(mn,"xorl"))&&comma&&!strcmp(a,z)){d=recovery_xreg(a);if(d<0)return 0;strcpy(r[d],"0");input_regs[d]=0;condition[0]=0;continue;}
        if((!strcmp(mn,"xor")||!strcmp(mn,"xorq"))&&comma){d=recovery_xreg64(a);if(d<0||!r[d][0]||recovery_atom(z,w,sizeof(w),r,&used,input_regs))return 0;recovery_mark_input(d,input_regs,&used);if(snprintf(e,sizeof(e),"(%s ^ %s)",r[d],w)>=(int)sizeof(e))return 0;snprintf(r[d],sizeof(r[d]),"%s",e);input_regs[d]=0;condition[0]=0;continue;}
        /* LEA is common in optimized integer code; lift base/index/scale expressions. */
        if((!strcmp(mn,"lea")||!strcmp(mn,"leaq"))&&comma){
            d=recovery_xreg64(a);
            if(d<0||recovery_lea_expression(z,v,sizeof(v),r,&used,input_regs)!=0)return 0;
            snprintf(r[d],sizeof(r[d]),"%s",v);input_regs[d]=0;continue;
        }
        return 0;
    }
    if(!ret||!result[0])return 0;
    FILE *f=fopen(path,"w");if(!f)return -1;int max=-1;for(int i=0;i<6;i++)if(used&(1<<i))max=i;
    {
        static const char *const parameter_names[] = {"a", "b", "c", "d", "e", "f"};
        fprintf(f, "module %s {\n    // %s\n    func %s(",
                name, recovery_expression_comment(result), name);
        for (int i = 0; i <= max; i++)
            fprintf(f, "%s%s: Int64", i ? ", " : "", parameter_names[i]);
        fprintf(f, "): Int64 {\n        return %s;\n    }\n}\n", result);
    }
    return fclose(f)==0?1:-1;
}

/* First structured-CFG source case: a single TEST reg,reg followed by
 * JE/JNE and two immediate-return arms.  This is intentionally narrower than
 * a general diamond: no values cross the edge, both arms terminate, and the
 * predicate is tied to the exact TEST instruction. */
static int recovery_lift_boolean_return_diamond(const char *path,
                                                 const char *name,
                                                 const RecoveryInsn *items,
                                                 size_t count) {
    static const int argument_registers[] = {5, 4, 3, 2, 8, 9};
    static const char *const argument_names[] = {"a", "b", "c", "d", "e", "f"};
    size_t test_index = SIZE_MAX, branch_index = SIZE_MAX, target_index;
    size_t branch_count = 0;
    int tested_register = -1, argument_index = -1;
    char test_mnemonic[32], branch_mnemonic[32], op1[128], op2[128];
    char condition[128], signature[256] = "";
    unsigned long long parsed_target;
    char *end;
    long long target_value, fallthrough_value;

    if (!recovery_lifter_abi_supported || count < 6) return 0;
    for (size_t i = 0; i < count; i++) {
        char mnemonic[32];
        if (recovery_instruction_mnemonic(&items[i], mnemonic, sizeof(mnemonic)) != 0)
            return 0;
        if (!strcmp(mnemonic, "test")) {
            if (test_index != SIZE_MAX) return 0;
            test_index = i;
        } else if (recovery_is_branch(mnemonic)) {
            if (!recovery_is_conditional_branch(mnemonic) || branch_index != SIZE_MAX)
                return 0;
            branch_index = i;
            branch_count++;
        }
    }
    if (test_index != 0 || branch_count != 1 ||
        branch_index != test_index + 1 ||
        !items[branch_index].has_branch_target) return 0;
    if (recovery_instruction_mnemonic(&items[test_index], test_mnemonic,
                                      sizeof(test_mnemonic)) != 0 ||
        recovery_instruction_mnemonic(&items[branch_index], branch_mnemonic,
                                      sizeof(branch_mnemonic)) != 0 ||
        (strcmp(branch_mnemonic, "je") && strcmp(branch_mnemonic, "jz") &&
         strcmp(branch_mnemonic, "jne") && strcmp(branch_mnemonic, "jnz")))
        return 0;
    if (sscanf(items[test_index].text, "%31s %127[^,], %127s",
               test_mnemonic, op1, op2) != 3) return 0;
    recovery_strip(op1);
    recovery_strip(op2);
    tested_register = recovery_xreg(op1);
    if (tested_register < 0 || tested_register != recovery_xreg(op2) ||
        recovery_register_bits(op1) != recovery_register_bits(op2) ||
        (recovery_register_bits(op1) != 32 && recovery_register_bits(op1) != 64))
        return 0;
    for (size_t i = 0; i < sizeof(argument_registers) / sizeof(argument_registers[0]); i++)
        if (argument_registers[i] == tested_register) argument_index = (int)i;
    if (argument_index < 0) return 0;

    errno = 0;
    parsed_target = items[branch_index].branch_target;
    target_index = recovery_find_address(items, count, parsed_target);
    if (target_index >= count || target_index <= branch_index + 1 ||
        target_index + 2 != count) return 0;

    /* Fall-through arm must be MOV EAX,imm; RET, immediately followed by
     * the target arm MOV EAX,imm; RET. */
    {
        char mnemonic[32], destination[64], immediate[64];
        if (recovery_instruction_mnemonic(&items[branch_index + 1], mnemonic,
                                          sizeof(mnemonic)) != 0 || strcmp(mnemonic, "mov") ||
            sscanf(items[branch_index + 1].text, "%31s %63[^,], %63s",
                   mnemonic, destination, immediate) != 3 || strcmp(destination, "eax"))
            return 0;
        errno = 0;
        fallthrough_value = strtoll(immediate, &end, 0);
        if (end == immediate || *end || errno) return 0;
        if (recovery_instruction_mnemonic(&items[branch_index + 2], mnemonic,
                                          sizeof(mnemonic)) != 0 ||
            !recovery_is_return(mnemonic)) return 0;
        if (recovery_instruction_mnemonic(&items[target_index], mnemonic,
                                          sizeof(mnemonic)) != 0 || strcmp(mnemonic, "mov") ||
            sscanf(items[target_index].text, "%31s %63[^,], %63s",
                   mnemonic, destination, immediate) != 3 || strcmp(destination, "eax"))
            return 0;
        errno = 0;
        target_value = strtoll(immediate, &end, 0);
        if (end == immediate || *end || errno) return 0;
        if (recovery_instruction_mnemonic(&items[target_index + 1], mnemonic,
                                          sizeof(mnemonic)) != 0 ||
            !recovery_is_return(mnemonic)) return 0;
    }
    /* There may be only padding between the fall-through RET and the target
     * label. Reject hidden instructions or a second control-flow edge. */
    for (size_t i = branch_index + 3; i < target_index; i++) {
        char mnemonic[32];
        if (recovery_instruction_mnemonic(&items[i], mnemonic, sizeof(mnemonic)) != 0 ||
            (strcmp(mnemonic, "nop") && strcmp(mnemonic, "nopl") &&
             strcmp(mnemonic, "nopw"))) return 0;
    }
    {
        const char *relation = (!strcmp(branch_mnemonic, "je") ||
                                !strcmp(branch_mnemonic, "jz")) ? "==" : "!=";
        if (recovery_register_bits(op1) == 32)
            snprintf(condition, sizeof(condition), "(%s & 4294967295) %s 0",
                     argument_names[argument_index], relation);
        else
            snprintf(condition, sizeof(condition), "%s %s 0",
                     argument_names[argument_index], relation);
    }

    for (int i = 0; i <= argument_index; i++) {
        size_t used = strlen(signature);
        int written = snprintf(signature + used, sizeof(signature) - used,
                               "%s%s: Int64", i ? ", " : "", argument_names[i]);
        if (written < 0 || (size_t)written >= sizeof(signature) - used) return 0;
    }
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f, "module %s {\n    func %s(%s): Int64 {\n"
               "        return if (%s) { %lld } else { %lld };\n"
               "    }\n}\n", name, name, signature,
            condition, target_value, fallthrough_value);
    return fclose(f) == 0 ? 1 : -1;
}

/* Narrow CMP/Jcc diamond: one argument register compared with an immediate,
 * followed by two immediate-return arms. The comparison width and signedness
 * are preserved explicitly; unsupported operand forms remain deferred. */
static int recovery_lift_cmp_return_diamond(const char *path,
                                             const char *name,
                                             const RecoveryInsn *items,
                                             size_t count) {
    static const int argument_registers[] = {5, 4, 3, 2, 8, 9};
    static const char *const argument_names[] = {"a", "b", "c", "d", "e", "f"};
    size_t branch_index = SIZE_MAX, branch_count = 0, target_index;
    int argument_index = -1, reg_bits;
    char cmp_mnemonic[32], branch_mnemonic[32], lhs[128], rhs[128];
    char condition[512], signature[256] = "", *end;
    long long immediate, target_value, fallthrough_value;
    const char *relation = NULL;
    int signed_relation = 0;

    if (!recovery_lifter_abi_supported || count < 6 ||
        recovery_instruction_mnemonic(&items[0], cmp_mnemonic,
                                      sizeof(cmp_mnemonic)) != 0 ||
        (strcmp(cmp_mnemonic, "cmp") && strcmp(cmp_mnemonic, "cmpq")))
        return 0;
    for (size_t i = 0; i < count; i++) {
        char mnemonic[32];
        if (recovery_instruction_mnemonic(&items[i], mnemonic, sizeof(mnemonic)) != 0)
            return 0;
        if (recovery_is_branch(mnemonic)) {
            if (!recovery_is_conditional_branch(mnemonic) || branch_index != SIZE_MAX)
                return 0;
            branch_index = i;
            branch_count++;
        }
    }
    if (branch_count != 1 || branch_index != 1 ||
        !items[branch_index].has_branch_target ||
        sscanf(items[0].text, "%31s %127[^,], %127s", cmp_mnemonic, lhs, rhs) != 3)
        return 0;
    recovery_strip(lhs);
    recovery_strip(rhs);
    {
        int reg = recovery_xreg(lhs);
        if (reg < 0) return 0;
        reg_bits = recovery_register_bits(lhs);
        if (reg_bits != 32 && reg_bits != 64) return 0;
        for (size_t i = 0; i < sizeof(argument_registers) / sizeof(argument_registers[0]); i++)
            if (argument_registers[i] == reg) argument_index = (int)i;
        if (argument_index < 0) return 0;
    }
    errno = 0;
    immediate = strtoll(rhs, &end, 0);
    if (end == rhs || *end || errno || immediate < INT32_MIN || immediate > INT32_MAX)
        return 0; /* x86-64 CMP immediate encodings sign-extend imm32. */
    if (recovery_instruction_mnemonic(&items[branch_index], branch_mnemonic,
                                      sizeof(branch_mnemonic)) != 0) return 0;
    if (!strcmp(branch_mnemonic, "je") || !strcmp(branch_mnemonic, "jz")) relation = "==";
    else if (!strcmp(branch_mnemonic, "jne") || !strcmp(branch_mnemonic, "jnz")) relation = "!=";
    else if (!strcmp(branch_mnemonic, "jl") || !strcmp(branch_mnemonic, "jnge")) relation = "<", signed_relation = 1;
    else if (!strcmp(branch_mnemonic, "jle") || !strcmp(branch_mnemonic, "jng")) relation = "<=", signed_relation = 1;
    else if (!strcmp(branch_mnemonic, "jg") || !strcmp(branch_mnemonic, "jnle")) relation = ">", signed_relation = 1;
    else if (!strcmp(branch_mnemonic, "jge") || !strcmp(branch_mnemonic, "jnl")) relation = ">=", signed_relation = 1;
    else if (!strcmp(branch_mnemonic, "jb") || !strcmp(branch_mnemonic, "jnae") || !strcmp(branch_mnemonic, "jc")) relation = "<";
    else if (!strcmp(branch_mnemonic, "jbe") || !strcmp(branch_mnemonic, "jna")) relation = "<=";
    else if (!strcmp(branch_mnemonic, "ja") || !strcmp(branch_mnemonic, "jnbe")) relation = ">";
    else if (!strcmp(branch_mnemonic, "jae") || !strcmp(branch_mnemonic, "jnb") || !strcmp(branch_mnemonic, "jnc")) relation = ">=";
    else return 0;

    target_index = recovery_find_address(items, count, items[branch_index].branch_target);
    if (target_index >= count || target_index <= branch_index + 1 || target_index + 2 != count)
        return 0;
    /* Both arms must be exactly MOV EAX, immediate; RET. */
    {
        char mnemonic[32], destination[64], value[64];
        if (recovery_instruction_mnemonic(&items[branch_index + 1], mnemonic,
                                          sizeof(mnemonic)) != 0 || strcmp(mnemonic, "mov") ||
            sscanf(items[branch_index + 1].text, "%31s %63[^,], %63s",
                   mnemonic, destination, value) != 3 || strcmp(destination, "eax")) return 0;
        errno = 0; fallthrough_value = strtoll(value, &end, 0);
        if (end == value || *end || errno) return 0;
        if (recovery_instruction_mnemonic(&items[branch_index + 2], mnemonic,
                                          sizeof(mnemonic)) != 0 || !recovery_is_return(mnemonic)) return 0;
        if (recovery_instruction_mnemonic(&items[target_index], mnemonic,
                                          sizeof(mnemonic)) != 0 || strcmp(mnemonic, "mov") ||
            sscanf(items[target_index].text, "%31s %63[^,], %63s",
                   mnemonic, destination, value) != 3 || strcmp(destination, "eax")) return 0;
        errno = 0; target_value = strtoll(value, &end, 0);
        if (end == value || *end || errno) return 0;
        if (recovery_instruction_mnemonic(&items[target_index + 1], mnemonic,
                                          sizeof(mnemonic)) != 0 || !recovery_is_return(mnemonic)) return 0;
    }
    for (size_t i = branch_index + 3; i < target_index; i++) {
        char mnemonic[32];
        if (recovery_instruction_mnemonic(&items[i], mnemonic, sizeof(mnemonic)) != 0 ||
            (strcmp(mnemonic, "nop") && strcmp(mnemonic, "nopl") && strcmp(mnemonic, "nopw")))
            return 0;
    }
    if (reg_bits == 32) {
        if (signed_relation)
            snprintf(condition, sizeof(condition), "((%s & 4294967295) as Int32) %s %lld",
                     argument_names[argument_index], relation, immediate);
        else
            snprintf(condition, sizeof(condition), "(%s & 4294967295) %s %lld",
                     argument_names[argument_index], relation, immediate);
    } else {
        /* Signed 64-bit relations are safe. Unsigned 64-bit relations need a
         * dedicated unsigned integer type/operator and are not guessed here. */
        if (!signed_relation && strcmp(relation, "==") && strcmp(relation, "!=")) return 0;
        snprintf(condition, sizeof(condition), "%s %s %lld",
                 argument_names[argument_index], relation, immediate);
    }
    for (int i = 0; i <= argument_index; i++) {
        size_t used = strlen(signature);
        int written = snprintf(signature + used, sizeof(signature) - used,
                               "%s%s: Int64", i ? ", " : "", argument_names[i]);
        if (written < 0 || (size_t)written >= sizeof(signature) - used) return 0;
    }
    {
        FILE *f = fopen(path, "w");
        if (!f) return -1;
        fprintf(f, "module %s {\n    func %s(%s): Int64 {\n"
                   "        return if (%s) { %lld } else { %lld };\n"
                   "    }\n}\n", name, name, signature,
                condition, target_value, fallthrough_value);
        return fclose(f) == 0 ? 1 : -1;
    }
}

/* CMP/Jcc diamond with independently computed 64-bit return arms.
 * Each arm is deliberately restricted to MOV RAX, argument; IMUL RAX,RAX,imm;
 * ADD/SUB RAX,imm; RET. This captures common arithmetic if/else functions
 * without pretending to handle arbitrary register dataflow or 32-bit wraparound. */
static int recovery_lift_cmp_arithmetic_diamond(const char *path,
                                                const char *name,
                                                const RecoveryInsn *items,
                                                size_t count) {
    static const char *const arg_regs[] = {"rdi", "rsi", "rdx", "rcx", "r8", "r9"};
    static const char *const arg_names[] = {"a", "b", "c", "d", "e", "f"};
    size_t branch = SIZE_MAX, target;
    char cmp[32], lhs[64], rhs[64], jcc[32], condition[512], signature[256] = "";
    char then_expr[512], else_expr[512], *end;
    long long immediate;
    int arg = -1;
    const char *relation = NULL;
    int signed_relation = 0;

    if (!recovery_lifter_abi_supported || count < 7 ||
        recovery_instruction_mnemonic(&items[0], cmp, sizeof(cmp)) != 0 ||
        (strcmp(cmp, "cmp") && strcmp(cmp, "cmpq")) ||
        sscanf(items[0].text, "%31s %63[^,], %63s", cmp, lhs, rhs) != 3)
        return 0;
    recovery_strip(lhs);
    recovery_strip(rhs);
    if (recovery_register_bits(lhs) != 64) return 0;
    for (int i = 0; i < 6; i++) if (!strcmp(lhs, arg_regs[i])) arg = i;
    if (arg < 0) return 0;
    errno = 0;
    immediate = strtoll(rhs, &end, 0);
    if (end == rhs || *end || errno || immediate < INT32_MIN || immediate > INT32_MAX)
        return 0;

    for (size_t i = 0; i < count; i++) {
        char mnemonic[32];
        if (recovery_instruction_mnemonic(&items[i], mnemonic, sizeof(mnemonic)) != 0)
            return 0;
        if (recovery_is_branch(mnemonic)) {
            if (!recovery_is_conditional_branch(mnemonic) || branch != SIZE_MAX)
                return 0;
            branch = i;
        }
    }
    if (branch != 1 || !items[branch].has_branch_target) return 0;
    if (recovery_instruction_mnemonic(&items[branch], jcc, sizeof(jcc)) != 0) return 0;
    if (!strcmp(jcc,"je") || !strcmp(jcc,"jz")) relation = "==";
    else if (!strcmp(jcc,"jne") || !strcmp(jcc,"jnz")) relation = "!=";
    else if (!strcmp(jcc,"jl") || !strcmp(jcc,"jnge")) relation = "<", signed_relation = 1;
    else if (!strcmp(jcc,"jle") || !strcmp(jcc,"jng")) relation = "<=", signed_relation = 1;
    else if (!strcmp(jcc,"jg") || !strcmp(jcc,"jnle")) relation = ">", signed_relation = 1;
    else if (!strcmp(jcc,"jge") || !strcmp(jcc,"jnl")) relation = ">=", signed_relation = 1;
    else if (!strcmp(jcc,"jb") || !strcmp(jcc,"jnae") || !strcmp(jcc,"jc")) relation = "<";
    else if (!strcmp(jcc,"jbe") || !strcmp(jcc,"jna")) relation = "<=";
    else if (!strcmp(jcc,"ja") || !strcmp(jcc,"jnbe")) relation = ">";
    else if (!strcmp(jcc,"jae") || !strcmp(jcc,"jnb") || !strcmp(jcc,"jnc")) relation = ">=";
    else return 0;
    if (!signed_relation && strcmp(relation,"==") && strcmp(relation,"!=")) return 0;
    target = recovery_find_address(items, count, items[branch].branch_target);
    if (target <= branch + 1 || target >= count) return 0;

    /* Translate one arm. The first instruction must copy the compared
     * argument into RAX. Subsequent operations are immediate-only. */
    for (int arm = 0; arm < 2; arm++) {
        size_t begin = arm ? target : branch + 1;
        size_t limit = arm ? count : target;
        char *out = arm ? then_expr : else_expr;
        int saw_ret = 0, saw_copy = 0;
        snprintf(out, 512, "%s", arg_names[arg]);
        for (size_t i = begin; i < limit; i++) {
            char text[2048], mnemonic[32], op1[128] = "", op2[128] = "", op3[128] = "";
            char *comma, *extra;
            snprintf(text, sizeof(text), "%s", items[i].text);
            if (sscanf(text, "%31s", mnemonic) != 1) return 0;
            if (!strcmp(mnemonic,"ret") || !strcmp(mnemonic,"retq")) {
                if (!saw_copy || i + 1 != limit) return 0;
                saw_ret = 1;
                break;
            }
            char *space = text;
            while (*space && !isspace((unsigned char)*space)) space++;
            while (*space && isspace((unsigned char)*space)) space++;
            comma = strchr(space, ',');
            if (comma) {
                *comma++ = 0;
                recovery_strip(space);
                recovery_strip(comma);
                extra = strchr(comma, ',');
                if (extra) { *extra++ = 0; recovery_strip(extra); }
                if (strlen(space) >= sizeof(op1) || strlen(comma) >= sizeof(op2) ||
                    (extra && strlen(extra) >= sizeof(op3))) return 0;
                strcpy(op1, space);
                strcpy(op2, comma);
                if (extra) strcpy(op3, extra);
            }
            if (!saw_copy) {
                if (strcmp(mnemonic,"mov") && strcmp(mnemonic,"movq")) return 0;
                if (strcmp(op1,"rax") || strcmp(op2,arg_regs[arg]) || op3[0]) return 0;
                saw_copy = 1;
                continue;
            }
            if (!strcmp(mnemonic,"imul") && !strcmp(op1,"rax") &&
                !strcmp(op2,"rax") && op3[0]) {
                errno = 0; long long factor = strtoll(op3,&end,0);
                if (end == op3 || *end || errno || factor < INT32_MIN || factor > INT32_MAX)
                    return 0; /* IMUL's encoded immediate is sign-extended imm32. */
                char next[512];
                if (snprintf(next,sizeof(next),"(%s * %lld)",out,factor) >= (int)sizeof(next)) return 0;
                strcpy(out,next);
            } else if ((!strcmp(mnemonic,"add") || !strcmp(mnemonic,"addq") ||
                        !strcmp(mnemonic,"sub") || !strcmp(mnemonic,"subq")) &&
                       !strcmp(op1,"rax") && op2[0] && !op3[0]) {
                errno = 0; long long value = strtoll(op2,&end,0);
                if (end == op2 || *end || errno || value < INT32_MIN || value > INT32_MAX)
                    return 0; /* ADD/SUB immediate encodings sign-extend imm32. */
                char next[512];
                if (snprintf(next,sizeof(next),"(%s %s %lld)",out,
                             (!strncmp(mnemonic,"sub",3) ? "-" : "+"),value) >= (int)sizeof(next)) return 0;
                strcpy(out,next);
            } else return 0;
        }
        if (!saw_ret) return 0;
    }

    if (snprintf(condition,sizeof(condition),"%s %s %lld",arg_names[arg],relation,immediate) >= (int)sizeof(condition)) return 0;
    for (int i = 0; i <= arg; i++) {
        size_t used = strlen(signature);
        int n = snprintf(signature + used,sizeof(signature)-used,"%s%s: Int64",i ? ", " : "",arg_names[i]);
        if (n < 0 || (size_t)n >= sizeof(signature)-used) return 0;
    }
    {
        FILE *f = fopen(path,"w");
        if (!f) return -1;
        fprintf(f,"module %s {\n    func %s(%s): Int64 {\n        return if (%s) { %s } else { %s };\n    }\n}\n",
                name,name,signature,condition,then_expr,else_expr);
        return fclose(f) == 0 ? 1 : -1;
    }
}

static int recovery_write_function(const char *out_path, const char *name,
                                   const RecoveryInsn *items, size_t count) {
    int lifted = recovery_lift_boolean_return_diamond(out_path, name, items, count);
    if (lifted < 0) return -1;
    if (lifted == 0) lifted = recovery_lift_cmp_return_diamond(out_path, name, items, count);
    if (lifted < 0) return -1;
    if (lifted == 0) lifted = recovery_lift_cmp_arithmetic_diamond(out_path, name, items, count);
    if (lifted < 0) return -1;
    if (lifted == 0) lifted = recovery_lift_simple(out_path, name, items, count);
    if (lifted < 0) return -1;
    /* Unsupported functions are intentionally omitted from source output.
     * A low-level instruction listing is not a production-ready Paxsy API. */
    return lifted > 0 ? 0 : 1;
}


static int recover_asm_sources(const char *bin) {
    char asm_dir[PAXSY_PATH_MAX], temp_root[PAXSY_PATH_MAX];
    char out_root[PAXSY_PATH_MAX], src_dir[PAXSY_PATH_MAX];
    DIR *dir;
    struct dirent *entry;
    size_t emitted_functions = 0, skipped_functions = 0;
    RecoveryCFGSummary cfg_total = {0};
    if (snprintf(out_root, sizeof(out_root), "%s.recovered", bin) >= (int)sizeof(out_root) ||
        snprintf(src_dir, sizeof(src_dir), "%s/src", out_root) >= (int)sizeof(src_dir) ||
        snprintf(temp_root, sizeof(temp_root), "%s/.recovery-asm", out_root) >= (int)sizeof(temp_root) ||
        snprintf(asm_dir, sizeof(asm_dir), "%s/src", temp_root) >= (int)sizeof(asm_dir))
        return -1;
    recovery_lifter_abi_supported = recovery_is_sysv_elf64(bin);
    if ((access(out_root, F_OK) == 0 && fs_remove_tree(out_root) != 0) ||
        fs_mkdir_p(src_dir) != 0 || fs_mkdir_p(asm_dir) != 0)
        return -1;
    if (paxsy_disassemble_to_dir(bin, asm_dir) != 0) {
        fs_remove_tree(out_root);
        return -1;
    }
    dir = opendir(asm_dir);
    if (!dir) return -1;
    while ((entry = readdir(dir)) != NULL) {
        char in_path[PAXSY_PATH_MAX], out_path[PAXSY_PATH_MAX];
        char stem[192], function_name[224], line[4096];
        RecoveryInsn *items = NULL;
        size_t count = 0, capacity = 0;
        FILE *in;
        size_t n;
        if (strcmp(strrchr(entry->d_name, '.') ? strrchr(entry->d_name, '.') : "", ".asm") != 0)
            continue;
        n = strlen(entry->d_name) - 4;
        if (n >= sizeof(stem)) n = sizeof(stem) - 1;
        memcpy(stem, entry->d_name, n); stem[n] = 0;
        snprintf(function_name, sizeof(function_name), "%s", stem);
        if (snprintf(in_path, sizeof(in_path), "%s/%s", asm_dir, entry->d_name) >= (int)sizeof(in_path) ||
            snprintf(out_path, sizeof(out_path), "%s/%s.px", src_dir, stem) >= (int)sizeof(out_path)) {
            closedir(dir); return -1;
        }
        in = fopen(in_path, "r");
        if (!in) { closedir(dir); return -1; }
        while (fgets(line, sizeof(line), in)) {
            RecoveryInsn item;
            if (!recovery_parse_insn(line, &item)) continue;
            if (count == capacity) {
                size_t next_cap = capacity ? capacity * 2 : 128;
                RecoveryInsn *next = realloc(items, next_cap * sizeof(*items));
                if (!next) { free(items); fclose(in); closedir(dir); return -1; }
                items = next; capacity = next_cap;
            }
            items[count++] = item;
        }
        if (ferror(in) || fclose(in) != 0) {
            free(items); closedir(dir); return -1;
        }
        /* Mark only actual local branch destinations. Emitting a label for
         * every instruction needlessly exhausts the native assembler's
         * per-statement label table on large, optimised functions. */
        {
            RecoveryCFGSummary function_cfg;
            if (recovery_analyze_cfg(items, count, &function_cfg) != 0) {
                free(items); closedir(dir); return -1;
            }
            cfg_total.basic_blocks += function_cfg.basic_blocks;
            cfg_total.reachable_blocks += function_cfg.reachable_blocks;
            cfg_total.control_edges += function_cfg.control_edges;
            cfg_total.conditional_branches += function_cfg.conditional_branches;
            cfg_total.back_edges += function_cfg.back_edges;
            cfg_total.natural_loop_back_edges += function_cfg.natural_loop_back_edges;
            cfg_total.natural_loops += function_cfg.natural_loops;
            cfg_total.postdominator_blocks += function_cfg.postdominator_blocks;
            cfg_total.branch_join_candidates += function_cfg.branch_join_candidates;
            cfg_total.simple_diamond_candidates += function_cfg.simple_diamond_candidates;
            cfg_total.structured_if_regions += function_cfg.structured_if_regions;
            cfg_total.regions_with_known_conditions += function_cfg.regions_with_known_conditions;
            cfg_total.regions_with_unknown_conditions += function_cfg.regions_with_unknown_conditions;
            cfg_total.postdominator_skipped_large_cfgs += function_cfg.postdominator_skipped_large_cfgs;
            cfg_total.unresolved_targets += function_cfg.unresolved_targets;
            cfg_total.register_definitions += function_cfg.register_definitions;
            cfg_total.register_merge_candidates += function_cfg.register_merge_candidates;
            cfg_total.phi_nodes += function_cfg.phi_nodes;
            cfg_total.phi_incoming_operands += function_cfg.phi_incoming_operands;
            cfg_total.branch_phi_nodes += function_cfg.branch_phi_nodes;
            cfg_total.branch_phi_values_resolved += function_cfg.branch_phi_values_resolved;
            cfg_total.branch_phi_values_unresolved += function_cfg.branch_phi_values_unresolved;
            cfg_total.branch_phi_values_ambiguous += function_cfg.branch_phi_values_ambiguous;
            cfg_total.register_reads += function_cfg.register_reads;
            cfg_total.resolved_register_uses += function_cfg.resolved_register_uses;
            cfg_total.phi_register_uses += function_cfg.phi_register_uses;
            cfg_total.unresolved_register_uses += function_cfg.unresolved_register_uses;
            cfg_total.dataflow_iterations += function_cfg.dataflow_iterations;
            cfg_total.flag_definitions += function_cfg.flag_definitions;
            cfg_total.flag_uses += function_cfg.flag_uses;
            cfg_total.resolved_flag_uses += function_cfg.resolved_flag_uses;
            cfg_total.unresolved_flag_uses += function_cfg.unresolved_flag_uses;
            cfg_total.phi_flag_uses += function_cfg.phi_flag_uses;
            cfg_total.flag_phi_nodes += function_cfg.flag_phi_nodes;
            cfg_total.flag_dataflow_iterations += function_cfg.flag_dataflow_iterations;
            cfg_total.flag_bit_definitions += function_cfg.flag_bit_definitions;
            cfg_total.flag_bit_uses += function_cfg.flag_bit_uses;
            cfg_total.resolved_flag_bit_uses += function_cfg.resolved_flag_bit_uses;
            cfg_total.unresolved_flag_bit_uses += function_cfg.unresolved_flag_bit_uses;
            cfg_total.resolved_cf_uses += function_cfg.resolved_cf_uses;
            cfg_total.unresolved_cf_uses += function_cfg.unresolved_cf_uses;
            cfg_total.flag_bit_phi_nodes += function_cfg.flag_bit_phi_nodes;
            cfg_total.flag_bit_dataflow_iterations += function_cfg.flag_bit_dataflow_iterations;
            cfg_total.symbolic_expression_nodes += function_cfg.symbolic_expression_nodes;
            cfg_total.resolved_symbolic_expressions += function_cfg.resolved_symbolic_expressions;
            cfg_total.symbolic_comparisons += function_cfg.symbolic_comparisons;
            cfg_total.symbolic_address_expressions += function_cfg.symbolic_address_expressions;
            cfg_total.typed_register_operands += function_cfg.typed_register_operands;
            cfg_total.typed_immediate_operands += function_cfg.typed_immediate_operands;
            cfg_total.typed_memory_operands += function_cfg.typed_memory_operands;
            cfg_total.unknown_symbolic_operands += function_cfg.unknown_symbolic_operands;
            cfg_total.parsed_memory_addresses += function_cfg.parsed_memory_addresses;
            cfg_total.unresolved_memory_addresses += function_cfg.unresolved_memory_addresses;
            cfg_total.register_writes_8 += function_cfg.register_writes_8;
            cfg_total.register_writes_16 += function_cfg.register_writes_16;
            cfg_total.register_writes_32 += function_cfg.register_writes_32;
            cfg_total.register_writes_64 += function_cfg.register_writes_64;
            cfg_total.zero_extending_32bit_writes += function_cfg.zero_extending_32bit_writes;
            cfg_total.conservative_partial_register_writes += function_cfg.conservative_partial_register_writes;
            cfg_total.linked_register_operand_definitions += function_cfg.linked_register_operand_definitions;
            cfg_total.linked_memory_address_registers += function_cfg.linked_memory_address_registers;
            cfg_total.linked_expression_inputs += function_cfg.linked_expression_inputs;
            cfg_total.phi_expression_inputs += function_cfg.phi_expression_inputs;
            cfg_total.branch_predicates += function_cfg.branch_predicates;
            cfg_total.compare_derived_branch_predicates += function_cfg.compare_derived_branch_predicates;
            cfg_total.test_derived_branch_predicates += function_cfg.test_derived_branch_predicates;
            cfg_total.unresolved_branch_predicates += function_cfg.unresolved_branch_predicates;
            cfg_total.phi_dependent_branch_predicates += function_cfg.phi_dependent_branch_predicates;
            cfg_total.cmp_branch_relations_recognized += function_cfg.cmp_branch_relations_recognized;
            cfg_total.cmp_branch_relations_unclassified += function_cfg.cmp_branch_relations_unclassified;
            cfg_total.cmp_predicates_with_typed_operands += function_cfg.cmp_predicates_with_typed_operands;
            cfg_total.test_predicates_with_typed_operands += function_cfg.test_predicates_with_typed_operands;
            cfg_total.predicates_with_incomplete_operands += function_cfg.predicates_with_incomplete_operands;
        }
        for (size_t i = 0; i < count; i++) {
            if (items[i].has_branch_target) {
                size_t target = recovery_find_address(items, count,
                                                       items[i].branch_target);
                if (target < count) items[target].is_target = 1;
            }
        }
        if (count) {
            int write_result = recovery_write_function(out_path, function_name, items, count);
            if (write_result < 0) { free(items); closedir(dir); return -1; }
            if (write_result == 0) emitted_functions++;
            else skipped_functions++;
        }
        free(items);
    }
    closedir(dir);
    if (fs_remove_tree(temp_root) != 0) {
        fprintf(stderr, "recovery: could not remove private disassembly workspace\n");
        return -1;
    }
    printf("Analysis: %zu blocks (%zu reachable), %zu edges, %zu branches, "
           "%zu natural loops, %zu register Phi candidates\n",
           cfg_total.basic_blocks, cfg_total.reachable_blocks,
           cfg_total.control_edges, cfg_total.conditional_branches,
           cfg_total.natural_loops, cfg_total.phi_nodes);
    printf("Predicates: CMP %zu (%zu typed), TEST %zu (%zu typed), "
           "%zu unresolved; symbolic expressions %zu\n",
           cfg_total.compare_derived_branch_predicates,
           cfg_total.cmp_predicates_with_typed_operands,
           cfg_total.test_derived_branch_predicates,
           cfg_total.test_predicates_with_typed_operands,
           cfg_total.unresolved_branch_predicates,
           cfg_total.symbolic_expression_nodes);
    if (emitted_functions == 0) {
        fs_remove_tree(out_root);
        fprintf(stderr,
                "recovery: no function in '%s' could be translated completely; "
                "no project was generated\n", bin);
        return -1;
    }
    if (write_project_manifest(bin, out_root) != 0) {
        fs_remove_tree(out_root);
        return -1;
    }
    printf("Paxsy project: %s\n", out_root);
    printf("Translated functions: %zu; skipped functions: %zu\n",
           emitted_functions, skipped_functions);
    printf("CFG: %zu blocks, %zu reachable, %zu conditional branches, "
           "%zu register merges\n", cfg_total.basic_blocks,
           cfg_total.reachable_blocks, cfg_total.conditional_branches,
           cfg_total.register_merge_candidates);
    return 0;
}

static int recovery_binary(const Cli *cli, char *binary, size_t cap) {
    const char *input = cli->path ? cli->path : ".";
    struct stat st;
    if (stat(input, &st) == 0 && S_ISREG(st.st_mode)) {
        return snprintf(binary, cap, "%s", input) < (int)cap ? 0 : -1;
    }
    if (stat(input, &st) != 0 || !S_ISDIR(st.st_mode)) return -1;
    {
        char cfg[PAXSY_PATH_MAX], name[128], target[64] = "";
        if (toml_find(input, cfg, sizeof(cfg)) != 0) return -1;
        if (!toml_get(cfg, "project", "name", name, sizeof(name)) || !name[0]) {
            const char *base = strrchr(cfg, '/');
            base = base ? base + 1 : cfg;
            size_t n = strlen(base);
            snprintf(name, sizeof(name), "%.*s", (int)(n > 5 ? n - 5 : n), base);
        }
        int pe = toml_get(cfg, "build", "target", target, sizeof(target)) &&
                 (strcmp(target, "pe") == 0 || strstr(target, "windows") != NULL);
        if (paxsy_output_path(input, cfg, name, pe, binary, cap) != 0)
            return -1;
        if (stat(binary, &st) != 0 || !S_ISREG(st.st_mode)) {
            Cli build_cli = *cli;
            build_cli.path = input;
            if (cmd_build(&build_cli) != 0) return -1;
            if (stat(binary, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
        }
    }
    return 0;
}

int cmd_recovery(const Cli *cli) {
    char binary[PAXSY_PATH_MAX];
    PaxsySourceArchive archive;
    int extracted;
    if (recovery_binary(cli, binary, sizeof(binary)) != 0) {
        fprintf(stderr,
                "recovery: expected a binary or a project directory with a configured build output\n");
        return 2;
    }
    extracted = paxsy_extract_sources(binary, &archive);
    if (extracted == 0) {
        int rc = recover_embedded_sources(binary, &archive);
        paxsy_source_archive_free(&archive);
        return rc == 0 ? 0 : 1;
    }
    if (extracted < 0) {
        fprintf(stderr,
                "recovery: '%s' has malformed or unsupported Paxsy source metadata\n",
                binary);
        return 1;
    }
    return recover_asm_sources(binary) == 0 ? 0 : 1;
}
