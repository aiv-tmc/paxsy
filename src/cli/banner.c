#include "common.h"
#include "banner.h"
#include "color.h"

/*
 * banner.c - all user-facing static text of the tool.
 * Colour escapes are enabled only for interactive terminal output.
 */

/* Renders the two-column block logo. Left column: logo; right column:
 * version line, documentation link and project site. */
void banner_print(FILE *out) {
    color_setup();
    fprintf(out,
        "%s████████████████%s\n"
        "%s      ██████████%s%s░░%s\t"
            "paxsy %s%s%s (%s%s%s, %s)\n"
        "%s  ████  ████████%s%s░░%s\n"
        "%s  ████  ████████%s%s░░%s\tRead the documentation here:\n"
        "%s      ██████████%s%s░░%s\t\t%shttps://github.com/aiv-tmc/paxsy/wiki%s\n"
        "%s  ██████████████%s%s░░%s\n"
        "%s  ██████████████%s%s░░%s\tOur official website:\n"
        "%s████████████████%s%s░░%s\t\t%shttps://paxsy.org%s\n"
        "%s  ░░░░░░░░░░░░░░░░%s\n\n",
        c_green, c_reset,
        c_green, c_reset, c_dim, c_reset,
        c_cyan, PAXSY_VERSION, c_reset, c_red, PAXSY_STATE, c_reset, PAXSY_DATE,
        c_green, c_reset, c_dim, c_reset,
        c_green, c_reset, c_dim, c_reset,
        c_green, c_reset, c_dim, c_reset, c_dim, c_reset,
        c_green, c_reset, c_dim, c_reset,
        c_green, c_reset, c_dim, c_reset,
        c_green, c_reset, c_dim, c_reset, c_dim, c_reset,
        c_dim, c_reset);
}

/* The essential commands, shown with the banner when paxsy runs
 * bare; the full reference answers --help. */
static void usage_heading(FILE *out, const char *label) {
    fprintf(out, "%s%s%s\n", c_cyan, label, c_reset);
}

void usage_short(FILE *out) {
    color_setup();
    fprintf(out,
        "%sUsage:%s paxsy <command> [options]\n\n",
        c_cyan, c_reset);
    usage_heading(out, "Commands:");
    fprintf(out,
        "    %snew <project>%s            Create a new project\n"
        "    %sbuild [path]%s             Build the target configured in <project>.toml\n"
        "    %scheck [path]%s             Verify syntax and semantics\n"
        "    %srun [path] [-- <args>]%s   Execute the configured runtime profile\n"
        "    %stest [path]%s              Discover and validate tests in tests/\n"
        "    %sbench [path]%s             Benchmark source files in benches/\n"
        "    %sfmt [path]%s               Format source files silently on success\n"
        "    %sclippy [path]%s            Check code quality\n"
        "    %sdebug [path]%s             Run the integrated debugger\n"
        "    %sclean [path]%s             Remove generated artifacts\n\n"
        "Run %s'paxsy --help'%s for the complete command reference.\n",
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset);
}

void usage_print(FILE *out) {
    color_setup();
    fprintf(out, "%sUsage:%s paxsy <command> [path] [arguments]\n\n",
            c_cyan, c_reset);

    usage_heading(out, "Commands:");
    fprintf(out,
        "    %snew <name>%s               Create a project\n"
        "    %sbuild [path]%s             Build the project\n"
        "    %scheck [path]%s             Check source without building\n"
        "    %srun [path] [-- args]%s     Run the configured execution profile\n"
        "    %stest [path]%s              Run project tests\n"
        "    %sbench [path]%s             Run benchmarks\n"
        "    %sfmt [path]%s               Format source files\n"
        "    %sclippy [path]%s            Check code quality\n"
        "    %sdebug [path]%s             Debug the project executable\n"
        "    %srecovery [path|binary]%s   Recover source or reconstruct machine code\n"
        "    %sclean [path]%s             Remove generated files\n"
        "    %stree [path]%s              Show project files\n\n",
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset);

    usage_heading(out, "Tools:");
    fprintf(out,
        "    %sfetch%s                    Refresh package index\n"
        "    %ssearch <term>%s            Search packages\n"
        "    %sinstall <pkg> [version]%s  Install a package\n"
        "    %suninstall <pkg>%s         Remove an installed package\n"
        "    %supdate <pkg> [version]%s  Update a package\n"
        "    %sadd <pkg> [version]%s     Add a project dependency\n"
        "    %sremove <pkg>%s            Remove a project dependency\n"
        "    %slist%s                     List installed packages\n"
        "    %spublish [path]%s           Prepare a distributable project\n"
        "    %smeta [path]%s              Show project metadata\n"
        "    %sconfig <key> [value]%s     Read or change a TOML setting\n"
        "    %sstate [path]%s             Create a frontend state archive\n"
        "    %sshared [path]%s            Create a shared frontend archive\n"
        "    %slink <out> -- <obj...>%s   Link object files\n\n",
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset);

    usage_heading(out, "Options:");
    fprintf(out,
        "    %s--check%s                  Check formatting without writing\n"
        "    %s--fix%s                    Apply safe clippy fixes\n"
        "    %s--no-git%s                 Create a project without Git\n"
        "    %s--verbose%s                Show additional progress\n"
        "    %s--profile%s                Show build timings; with run, select a profile\n"
        "    %srun --profile NAME%s       Select a [run.NAME] execution profile\n"
        "    %s-q, --quiet%s              Hide optional progress\n"
        "    %s-h, --help%s               Show this help\n"
        "    %s-v, --version%s            Show version\n"
        "    %s-l, --license%s            Show license\n\n",
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset,
        c_bold, c_reset);
}

/* License identity and canonical text location shown by --license. */
void license_print(FILE *out) {
    fprintf(out,
        "paxsy %s - Apache License, Version 2.0\n"
        "Copyright 2026 Paxsy contributors\n\n"
        "Licensed under the Apache License, Version 2.0 (the \"License\");\n"
        "you may not use this file except in compliance with the License.\n"
        "You may obtain a copy of the License at\n\n"
        "    https://www.apache.org/licenses/LICENSE-2.0\n\n"
        "Unless required by applicable law or agreed to in writing,\n"
        "software distributed under the License is distributed on an \"AS IS\" BASIS,\n"
        "WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.\n"
        "See LICENSE and NOTICE in the source distribution.\n", PAXSY_VERSION);
}
