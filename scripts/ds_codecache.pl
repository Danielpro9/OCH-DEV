#!/usr/bin/perl
# Plain DS code cache: most game code lives in the ROM, not in RAM.
#
# The DS has 4 MB of RAM and the game's code alone is ~1.6 MB. This tool splits
# the linked ARM9 program in two:
#
#   resident  code that is always in RAM: the libraries, the hand-written
#             assembler, interrupt handlers and everything they call, functions
#             too small to be worth a stub, whatever ds_codecache_resident.txt
#             names, and what a profiling run saw running while the game is
#             played (ds_codecache_profile.txt).
#   cold      every other function. Its bytes go to a blob appended to the .nds;
#             at run time DsiCodeCache.cpp copies the module that holds a function
#             into a RAM arena the first time it is called and drops modules that
#             have not been used lately when the arena is full.
#
# Every reference to a cold function from outside its module goes through an
# 8-byte ARM stub in RAM (g_ccStubs): "mov ip, pc; b miss" while the function is
# not loaded, "ldr pc, [pc, #-4]; .word <copy>" while it is. Calls, vtables and
# function pointers all hold the stub's address, which never changes.
#
# The link is done twice (see Makefile.game):
#
#   plan    reads the first link (normal layout, --emit-relocs) and writes the
#           linker script fragment that moves the cold sections into .cold, an
#           output section linked at an address no resident code uses, and
#           (fifth argument) the one that moves the code only the global
#           constructors run into dsiboot, reclaimed once the game has started.
#   build   reads the second link: points every reference to a cold function at
#           its stub, cuts .cold into modules, writes the blob (code, the
#           relocations each module needs when it is loaded somewhere else, its
#           exception index entries) and an ELF for ndstool without .cold.
#   append  puts the blob after the ROM and records its offset in the ARM9
#           binary (g_ccRomOffset).
#
# The profile comes from a build with DSI_CC_PROFILE (and CC_PROFILE=1
# CC_MODULE_BYTES=0: every function its own module) played by the emulator
# autopilot (DSI_EMU_TEST): the debugger dumps which modules ran in which phase,
# and `profile` merges that into ds_codecache_profile.txt.
#
# Perl, not Python: the build runs inside the BlocksDS Docker image, which ships
# Perl only (like pack_ds_rom.pl). Core Perl alone, nothing from CPAN.
#
#     perl ds_codecache.pl plan    A.elf A.map resident.txt out_cold.ld [out_boot.ld]
#     perl ds_codecache.pl build   B.elf B.map out.elf out.bin [report.txt]
#     perl ds_codecache.pl append  rom.nds blob.bin B.elf
#     perl ds_codecache.pl profile report.txt use.bin profile.txt [intervals.bin min_share]
#     perl ds_codecache.pl stubs   report.txt misses.bin profile.txt [min [often [kb elf]]]
#     perl ds_codecache.pl stubsgui report.txt guimisses.bin profile.txt [min]
#
# `stubs` takes a play run of an ordinary test build instead (DSI_EMU_TEST:
# g_ccStubMisses, one 16-bit count per stub of how often a call went through
# the miss path): every cold function called from outside its module during
# play at least min times (default 1) is marked "play now and then" (8), and
# at least `often` times (default 30) "play, often" (16), so the next plan
# packs them together -- the often ones first -- instead of next to code play
# never runs (a flight touched 535 KB of modules for 215 KB of functions).
# With kb and the run's ELF, the functions with the most misses per byte go
# resident ("play", 4) up to kb KB: tiny ones called all the time (a 44-byte
# getter was 175 module loads in one flight) cost less RAM there than the
# loads they cause.
#
# `stubsgui` takes the same build's misses with a screen open in play
# (g_ccStubMissesGui: the inventory, the pause menu): the functions play itself
# does not need are marked "screen in play" (32) and packed together after
# play's, not among the menus' code -- with the world still drawn and ticked
# under an open inventory, the two did not fit the arena together and each
# frame read ~10 modules again (an emulator flight: 3196 loads, 5.7 s).
use strict;
use warnings;

sub slurp
{
    my ($path) = @_;
    open(my $f, '<:raw', $path) or die "ds_codecache: $path: $!\n";
    local $/;
    my $d = <$f>;
    close $f;
    return defined $d ? $d : '';
}

sub spew
{
    my ($path, $data) = @_;
    open(my $f, '>:raw', $path) or die "ds_codecache: $path: $!\n";
    print $f $data;
    close $f or die "ds_codecache: $path: $!\n";
}

sub text_lines
{
    my ($path) = @_;
    my @l = split /\n/, slurp($path), -1;
    return @l;
}

sub basename { my ($p) = @_; $p =~ s{.*/}{}s; return $p; }
sub dirname { my ($p) = @_; return $p =~ m{^(.*)/} ? $1 : '.'; }

sub sx
{
    my ($v, $bits) = @_;
    return ($v & (1 << ($bits - 1))) ? $v - (1 << $bits) : $v;
}

sub bit_length
{
    my ($x) = @_;
    my $n = 0;
    while ($x > 0) { $x >>= 1; $n++; }
    return $n;
}

# Upper bound in a sorted array: index of the first element > $a.
sub bisect_right
{
    my ($arr, $a) = @_;
    my ($lo, $hi) = (0, scalar @$arr);
    while ($lo < $hi)
    {
        my $mid = ($lo + $hi) >> 1;
        if ($a < $arr->[$mid]) { $hi = $mid; } else { $lo = $mid + 1; }
    }
    return $lo;
}

my @CRC_TABLE;
sub crc32
{
    my ($data) = @_;
    if (!@CRC_TABLE)
    {
        for my $n (0 .. 255)
        {
            my $c = $n;
            for (1 .. 8) { $c = ($c & 1) ? (0xedb88320 ^ ($c >> 1)) : ($c >> 1); }
            $CRC_TABLE[$n] = $c;
        }
    }
    my $crc = 0xffffffff;
    for my $b (unpack('C*', $data))
    {
        $crc = $CRC_TABLE[($crc ^ $b) & 0xff] ^ ($crc >> 8);
    }
    return $crc ^ 0xffffffff;
}

# ---------------------------------------------------------------- ELF reading

package Elf;

sub new
{
    my ($class, $path) = @_;
    my $d = main::slurp($path);
    die "$path: not a little-endian ELF32 file\n"
        unless substr($d, 0, 4) eq "\x7fELF" && ord(substr($d, 4, 1)) == 1 && ord(substr($d, 5, 1)) == 1;
    my $self = bless { path => $path, data => $d }, $class;
    @$self{qw(e_type e_machine e_version e_entry e_phoff e_shoff e_flags e_ehsize e_phentsize e_phnum
              e_shentsize e_shnum e_shstrndx)} = unpack('v v V V V V V v v v v v v', substr($d, 16, 36));
    my @secs;
    for my $i (0 .. $self->{e_shnum} - 1)
    {
        my %s;
        @s{qw(name type flags addr off size link info align entsize)} =
            unpack('V10', substr($d, $self->{e_shoff} + $i * 40, 40));
        $s{idx} = $i;
        push @secs, \%s;
    }
    my $shstr = $secs[$self->{e_shstrndx}];
    $_->{name} = $self->cstr($shstr->{off} + $_->{name}) for @secs;
    $self->{sections} = \@secs;
    $self->{by_name} = { map { ($_->{name} => $_) } @secs };
    $self->{alloc} = [sort { $a->{addr} <=> $b->{addr} }
                      grep { ($_->{flags} & 2) && $_->{type} != 8 && $_->{size} } @secs];
    return $self;
}

sub cstr
{
    my ($self, $off) = @_;
    my $end = index($self->{data}, "\0", $off);
    return substr($self->{data}, $off, $end - $off);
}

# [name, value, size, type, bind, shndx] for each symbol.
sub symbols
{
    my ($self) = @_;
    my $st = $self->{by_name}{'.symtab'};
    my $so = $self->{sections}[$st->{link}]{off};
    my @out;
    for my $i (0 .. int($st->{size} / 16) - 1)
    {
        my ($nm, $val, $size, $info, $other, $shndx) = unpack('V V V C C v', substr($self->{data}, $st->{off} + $i * 16, 16));
        push @out, [$self->cstr($so + $nm), $val, $size, $info & 15, $info >> 4, $shndx];
    }
    return @out;
}

sub rels
{
    my ($self, $sec) = @_;
    my @w = unpack('V*', substr($self->{data}, $sec->{off}, $sec->{size} - $sec->{size} % 8));
    my @out;
    for (my $i = 0; $i < @w; $i += 2) { push @out, [$w[$i], $w[$i + 1]]; }
    return @out;
}

sub file_off
{
    my ($self, $addr) = @_;
    for my $s (@{$self->{alloc}})
    {
        return $s->{off} + $addr - $s->{addr} if $s->{addr} <= $addr && $addr < $s->{addr} + $s->{size};
    }
    die sprintf("ds_codecache: no file bytes at %08x\n", $addr);
}

sub u16 { my ($self, $a) = @_; return unpack('v', substr($self->{data}, $self->file_off($a), 2)); }
sub u32 { my ($self, $a) = @_; return unpack('V', substr($self->{data}, $self->file_off($a), 4)); }
sub w16 { my ($self, $a, $v) = @_; substr($self->{data}, $self->file_off($a), 2, pack('v', $v & 0xffff)); }
sub w32 { my ($self, $a, $v) = @_; substr($self->{data}, $self->file_off($a), 4, pack('V', $v & 0xffffffff)); }

package main;

# ------------------------------------------------------------- instructions

sub R_ARM_ABS32 () { 2 }
sub R_ARM_THM_CALL () { 10 }
sub R_ARM_CALL () { 28 }
sub R_ARM_JUMP24 () { 29 }
sub R_ARM_TARGET1 () { 38 }
sub R_ARM_TARGET2 () { 41 }
sub R_ARM_PREL31 () { 42 }

# Target of a Thumb BL/BLX pair at pc, and whether it is BLX.
sub thumb_bl_decode
{
    my ($hi, $lo, $pc) = @_;
    die sprintf("ds_codecache: not a BL/BLX pair at %08x\n", $pc)
        unless ($hi & 0xf800) == 0xf000 && ($lo & 0xe800) == 0xe800;
    my $off = sx((($hi & 0x7ff) << 12) | (($lo & 0x7ff) << 1), 23);
    my $blx = ($lo & 0xf800) == 0xe800;
    my $t = $pc + 4 + $off;
    return ($blx ? $t - ($t % 4) : $t, $blx);
}

sub thumb_bl_encode
{
    my ($pc, $target, $blx) = @_;
    my $base = $blx ? ($pc + 4) - (($pc + 4) % 4) : $pc + 4;
    my $off = $target - $base;
    die "ds_codecache: misaligned BLX\n" if $blx && $off % 4;
    die sprintf("ds_codecache: Thumb BL out of range at %08x -> %08x\n", $pc, $target)
        unless -(1 << 22) <= $off && $off < (1 << 22);
    my $hi = 0xf000 | (($off >> 12) & 0x7ff);
    my $lo = ($blx ? 0xe800 : 0xf800) | (($off >> 1) & 0x7ff);
    return ($hi, $lo);
}

sub arm_branch_decode
{
    my ($ins, $pc) = @_;
    if (($ins >> 25) == 0x7d)                       # BLX imm: always to Thumb
    {
        return ($pc + 8 + sx($ins & 0xffffff, 24) * 4 + ((($ins >> 24) & 1) << 1), 'blx');
    }
    die sprintf("ds_codecache: not a branch at %08x: %08x\n", $pc, $ins) unless (($ins >> 25) & 7) == 5;
    return ($pc + 8 + sx($ins & 0xffffff, 24) * 4, ($ins & (1 << 24)) ? 'bl' : 'b');
}

# B/BL with the condition and link bit of ins (BLX imm becomes BL).
sub arm_branch_encode
{
    my ($pc, $target, $ins) = @_;
    $ins = 0xeb000000 if ($ins >> 25) == 0x7d;
    my $off = $target - ($pc + 8);
    die "ds_codecache: ARM branch out of range\n" unless $off % 4 == 0 && -(1 << 25) <= $off && $off < (1 << 25);
    return ($ins & 0xff000000) | (($off >> 2) & 0xffffff);
}

# ------------------------------------------------------------------ map file

# Input sections of the named output sections: [output, name, addr, size, file].
sub map_input_sections
{
    my ($path, @outputs) = @_;
    my %outs = map { ($_ => 1) } @outputs;
    my @res;
    my $cur;
    my @lines = split /\n/, slurp($path), -1;
    my ($i, $n) = (0, scalar @lines);
    while ($i < $n)
    {
        my $line = $lines[$i];
        if ($line ne '' && $line !~ /^\s/)
        {
            my @parts = split ' ', $line;
            $cur = (@parts && $outs{$parts[0]}) ? $parts[0] : undef;
            $i++;
            next;
        }
        if (defined $cur && $line =~ /^ [^ *]/)
        {
            my @parts = split ' ', $line;
            if (@parts == 1 && $i + 1 < $n)
            {
                my @nxt = split ' ', $lines[$i + 1];
                if (@nxt >= 3 && $nxt[0] =~ /^0x/ && $nxt[1] =~ /^0x/)
                {
                    push @res, [$cur, $parts[0], hex($nxt[0]), hex($nxt[1]), join(' ', @nxt[2 .. $#nxt])];
                    $i += 2;
                    next;
                }
            }
            elsif (@parts >= 4 && $parts[1] =~ /^0x/ && $parts[2] =~ /^0x/)
            {
                push @res, [$cur, $parts[0], hex($parts[1]), hex($parts[2]), join(' ', @parts[3 .. $#parts])];
            }
        }
        $i++;
    }
    return @res;
}

# -------------------------------------------------------------------- program

# The linked image as input sections ("units") and the references between them.
package Program;

sub new
{
    my ($class, $elf_path, $map_path) = @_;
    my $e = Elf->new($elf_path);
    my $self = bless { e => $e }, $class;
    my @units = sort { $a->[2] <=> $b->[2] } grep { $_->[3] > 0 } main::map_input_sections($map_path, '.text', '.cold');
    $self->{units} = \@units;
    $self->{ustart} = [map { $_->[2] } @units];
    $self->{funcs} = {};      # unit -> [[addr|thumb, name]]
    $self->{fn_at} = {};      # address (no thumb bit) -> [value, name]
    $self->{veneers} = {};    # veneer address -> target (with thumb bit)
    $self->{veneer_order} = [];
    for my $s ($e->symbols())
    {
        my ($name, $val, $size, $typ, $bind, $shndx) = @$s;
        next unless $typ == 2;
        my $a = $val - ($val % 2);
        my $u = $self->unit_at($a);
        next unless defined $u;
        if ($name =~ /(?:_from_arm|_from_thumb|_veneer)\z/ && $e->u32($a) == 0xe51ff004)
        {
            push @{$self->{veneer_order}}, $a unless exists $self->{veneers}{$a};
            $self->{veneers}{$a} = $e->u32($a + 4);
            next;
        }
        push @{$self->{funcs}{$u}}, [$val, $name];
        $self->{fn_at}{$a} = [$val, $name] unless exists $self->{fn_at}{$a};
    }
    # Every reference from allocated sections into .text/.cold:
    # [site, rtype, target address without thumb bit, value as linked, section].
    my @refs;
    my @odd;
    for my $rs (@{$e->{sections}})
    {
        next unless $rs->{type} == 9 && ($e->{sections}[$rs->{info}]{flags} & 2);
        my $into = $e->{sections}[$rs->{info}]{name};
        for my $r ($e->rels($rs))
        {
            my ($off, $info) = @$r;
            my $t = $info & 0xff;
            my ($tgt, $v);
            $t = main::R_ARM_ABS32 if $t == main::R_ARM_TARGET1;   # .init_array entries: absolute on this target
            if ($t == main::R_ARM_ABS32)
            {
                $v = $e->u32($off);
                $tgt = $v - ($v % 2);
            }
            elsif ($t == main::R_ARM_THM_CALL)
            {
                my ($hi, $lo) = ($e->u16($off), $e->u16($off + 2));
                next if ($hi & 0xf800) != 0xf000 || ($lo & 0xe800) != 0xe800;   # a call to an undefined weak symbol, made a no-op
                ($tgt) = main::thumb_bl_decode($hi, $lo, $off);
                $v = $tgt;
            }
            elsif ($t == main::R_ARM_CALL || $t == main::R_ARM_JUMP24)
            {
                my $ins = $e->u32($off);
                next if ($ins >> 25) != 0x7d && (($ins >> 25) & 7) != 5;
                ($tgt) = main::arm_branch_decode($ins, $off);
                $v = $tgt;
            }
            elsif ($t == main::R_ARM_PREL31 && $into eq 'ARM.exidx')
            {
                next;
            }
            else
            {
                # Anything else must not name code (a word the tool would not redirect).
                if ($t != 0 && $t != main::R_ARM_TARGET2)
                {
                    my $w = $e->u32($off);
                    if (defined $self->unit_at($w - ($w % 2)) && $into ne 'ARM.exidx' && $into !~ /^\.ARM\.extab/)
                    {
                        push @odd, [$off, $t, $into];
                    }
                }
                next;
            }
            # Kept when it names code here, or when it is a branch out of code
            # here (to ITCM, to the boot or menu sections...): a module that
            # moves has to correct it.
            next if !defined $self->unit_at($tgt) && !exists $self->{veneers}{$tgt} &&
                ($t == main::R_ARM_ABS32 || !defined $self->unit_at($off));
            push @refs, [$off, $t, $tgt, $v, $into];
        }
    }
    $self->{refs} = \@refs;
    $self->{odd} = \@odd;
    return $self;
}

sub unit_at
{
    my ($self, $a) = @_;
    my $i = main::bisect_right($self->{ustart}, $a) - 1;
    return $i if $i >= 0 && $a < $self->{ustart}[$i] + $self->{units}[$i][3];
    return undef;
}

# The final target (with thumb bit) of a branch to a, following one veneer.
sub through_veneer
{
    my ($self, $a) = @_;
    return $self->{veneers}{$a} if exists $self->{veneers}{$a};
    my $v = $self->{fn_at}{$a};
    return $v ? $v->[0] : $a;
}

package main;

# ----------------------------------------------------------------------- plan

sub load_rules
{
    my ($path) = @_;
    my %rules = (resident => [], irq_roots => [], loader_roots => []);
    my $key = 'resident';
    for my $line (text_lines($path))
    {
        $line =~ s/#.*//s;
        $line =~ s/^\s+|\s+$//g;
        next if $line eq '';
        if ($line =~ /^\[(.*)\]$/)
        {
            $key = $1;
            $rules{$key} ||= [];
            next;
        }
        push @{$rules{$key}}, $line;
    }
    return \%rules;
}

sub MIN_COLD_BYTES () { 32 }
sub STUB_SPARE () { 128 }

# A section name without GCC's clone numbers, which move between builds.
# The name a section goes by across builds. ".lto_priv.N" goes entirely: the
# link-time optimizer adds it to a file-local function when that function lands
# in another partition than a caller, which any edit elsewhere can change -- and
# then the function no longer matched its profile line and silently left RAM
# (the mesher's fillSlabBegin, verifySlabRows, ... after an unrelated change).
sub normalize
{
    my ($s) = @_;
    $s =~ s/\.lto_priv(?:\.\d+)?//g;
    $s =~ s/\.(constprop|isra|part|cold|localalias)\.\d+/.$1/g;
    return $s;
}

# The profile next to the rules (ds_codecache_profile.txt): for each section a
# profiling run saw called, the phases it ran in (bit 0 start-up and menus, bit 1
# world creation, bit 2 play, bit 3 play now and then). Ignored by the profiling
# build itself (CC_PROFILE=1).
sub load_profile
{
    my ($rules_path) = @_;
    return {} if defined $ENV{CC_PROFILE} && $ENV{CC_PROFILE} eq '1';
    my $path = dirname($rules_path) . '/ds_codecache_profile.txt';
    return {} unless -e $path;
    my %prof;
    for my $line (text_lines($path))
    {
        $line =~ s/#.*//s;
        $line =~ s/^\s+|\s+$//g;
        next if $line eq '';
        my ($bits, $name) = split ' ', $line, 2;
        $name = normalize($name);   # profiles written before normalize() dropped .lto_priv
        $prof{$name} = ($prof{$name} || 0) | ($bits =~ /^0x/i ? hex($bits) : 0 + $bits);
    }
    return \%prof;
}

# fnmatch.fnmatchcase: shell wildcards over the whole name.
sub glob_regex
{
    my ($p) = @_;
    my $r = '';
    my ($i, $n) = (0, length $p);
    while ($i < $n)
    {
        my $c = substr($p, $i++, 1);
        if ($c eq '*') { $r .= '.*'; }
        elsif ($c eq '?') { $r .= '.'; }
        elsif ($c eq '[')
        {
            my $j = $i;
            $j++ if $j < $n && substr($p, $j, 1) eq '!';
            $j++ if $j < $n && substr($p, $j, 1) eq ']';
            $j++ while $j < $n && substr($p, $j, 1) ne ']';
            if ($j >= $n) { $r .= '\\['; }
            else
            {
                my $stuff = substr($p, $i, $j - $i);
                $i = $j + 1;
                $stuff =~ s/\\/\\\\/g;
                $stuff =~ s/^!/^/;
                $r .= "[$stuff]";
            }
        }
        else { $r .= quotemeta($c); }
    }
    return qr/\A(?:$r)\z/s;
}

sub closure
{
    my ($roots, $edges) = @_;
    my %seen;
    my @stack = @$roots;
    while (@stack)
    {
        my $x = pop @stack;
        next if $seen{$x}++;
        push @stack, keys %{$edges->{$x}} if $edges->{$x};
    }
    return \%seen;
}

sub plan
{
    my ($elf_path, $map_path, $rules_path, $out_path, $boot_path) = @_;
    my $p = Program->new($elf_path, $map_path);
    my $rules = load_rules($rules_path);
    my $U = $p->{units};
    my %cand;
    for my $i (0 .. $#$U)
    {
        my $u = $U->[$i];
        $cand{$i} = 1 if $u->[0] eq '.text' && $u->[1] =~ /^\.text\./ && index($u->[4], '.ltrans') >= 0 &&
            $u->[3] >= MIN_COLD_BYTES;
    }
    # Start-up code for dsiboot (cc_boot.ld): the global constructors' own
    # code, which runs once before main() and then sat in RAM for the whole
    # game (18 KB). GCC names it .text.startup.* -- main() too, which runs
    # for the whole game and stays out -- but the name alone is not enough:
    # identical code folding left an 18-byte hash helper that play code calls
    # (DataWatcher::addObject, NBTTagCompound::setTag) in one. So a section
    # goes only when every reference to it comes from .init_array, from the
    # DSI_BOOT_CODE functions (dsiboot) or from the set itself, and when no
    # section outside the set has its name (cc_boot.ld names sections).
    my %boot;
    if (defined $boot_path)
    {
        for my $i (0 .. $#$U)
        {
            my $u = $U->[$i];
            $boot{$i} = 1 if $u->[0] eq '.text' && $u->[1] =~ /^\.text\.startup\./ && $u->[1] ne '.text.startup.main';
        }
        my %same_name;
        push @{$same_name{$U->[$_][1]}}, $_ for 0 .. $#$U;
        my $changed = 1;
        while ($changed)
        {
            $changed = 0;
            for my $i (keys %boot)
            {
                next unless grep { !$boot{$_} } @{$same_name{$U->[$i][1]}};
                delete $boot{$i};
                $changed = 1;
            }
            for my $r (@{$p->{refs}})
            {
                my ($site, $t, $tgt, $v, $into) = @$r;
                my $final = $p->through_veneer($tgt);
                $final -= $final % 2;
                my $tu = $p->unit_at($final);
                next unless defined $tu && $boot{$tu};
                my $su = $p->unit_at($site);
                next if defined $su ? ($su == $tu || $boot{$su}) :
                    ($into eq '.init_array' || $into eq '.preinit_array' || $into eq 'dsiboot');
                delete $boot{$tu};
                $changed = 1;
            }
        }
        delete $cand{$_} for keys %boot;
        my $btext = "/* Generated by scripts/ds_codecache.pl plan: start-up code for dsiboot, in link order. */\n";
        my ($bbytes, %bseen) = (0);
        for my $i (sort { $U->[$a][2] <=> $U->[$b][2] } keys %boot)
        {
            $bbytes += $U->[$i][3];
            my $nm = $U->[$i][1];
            next if $bseen{$nm}++;
            $btext .= "        *($nm)\n";
        }
        spew($boot_path, $btext);
        printf "ds_codecache plan: %d bytes of start-up code (%d sections) go to dsiboot\n", $bbytes, scalar(keys %boot);
    }
    # Unit graph: every reference, and the calls alone.
    my (%out, %calls, %interior);
    for my $r (@{$p->{refs}})
    {
        my ($site, $t, $tgt, $v, $into) = @$r;
        my $su = $p->unit_at($site);
        $su = -1 unless defined $su;
        my $final = $p->through_veneer($tgt);
        $final -= $final % 2;
        my $tu = $p->unit_at($final);
        next if !defined $tu || $tu == $su;
        $interior{$tu} = 1 unless exists $p->{fn_at}{$final};
        $out{$su}{$tu} = 1;
        $calls{$su}{$tu} = 1 if $t != R_ARM_ABS32;
    }
    my %names;
    for my $u (sort { $a <=> $b } keys %{$p->{funcs}})
    {
        push @{$names{$_->[1]}}, $u for @{$p->{funcs}{$u}};
    }
    my $units_matching = sub {
        my ($pattern) = @_;
        my %hit;
        if ($pattern =~ /[*?\[]/)
        {
            my $re = glob_regex($pattern);
            for my $n (keys %names)
            {
                if ($n =~ $re) { $hit{$_} = 1 for @{$names{$n}}; }
            }
        }
        elsif ($names{$pattern})
        {
            $hit{$_} = 1 for @{$names{$pattern}};
        }
        return \%hit;
    };

    my %keep;
    my @why_order;
    my $keep_as = sub {
        my ($i, $why) = @_;
        return if exists $keep{$i};
        $keep{$i} = $why;
        push @why_order, $why unless grep { $_ eq $why } @why_order;
    };
    $keep_as->($_, 'address inside it is taken') for sort { $a <=> $b } grep { $cand{$_} } keys %interior;
    my $prof = load_profile($rules_path);
    for my $i (sort { $a <=> $b } keys %cand)
    {
        $keep_as->($i, 'runs during play (profile)') if ($prof->{normalize($U->[$i][1])} || 0) & 4;
    }
    for my $pat (@{$rules->{resident}})
    {
        $keep_as->($_, 'listed resident') for sort { $a <=> $b } grep { $cand{$_} } keys %{$units_matching->($pat)};
    }
    for my $kw (['irq_roots', 'runs in an interrupt'], ['loader_roots', 'loads the cold code'])
    {
        my ($key, $why) = @$kw;
        my %roots;
        for my $rule (@{$rules->{$key} || []})
        {
            # "?pattern": a root only some builds have (Wi-Fi, DSi, profiler).
            my $pat = $rule;
            my $optional = $pat =~ s/^\?//;
            my $hit = $units_matching->($pat);
            print STDERR "ds_codecache: warning: $key root $pat not found\n" unless %$hit || $optional;
            $roots{$_} = 1 for keys %$hit;
        }
        my $c = closure([keys %roots], \%out);
        $keep_as->($_, $why) for sort { $a <=> $b } grep { $cand{$_} } keys %$c;
    }
    # The global constructors run before main(), before the card can be read.
    my %ctors;
    for my $r (@{$p->{refs}})
    {
        next unless $r->[4] eq '.init_array' || $r->[4] eq '.preinit_array';
        my $u = $p->unit_at($r->[2]);
        $ctors{$u} = 1 if defined $u;
    }
    {
        my $c = closure([keys %ctors], \%calls);
        $keep_as->($_, 'runs before main()') for sort { $a <=> $b } grep { $cand{$_} } keys %$c;
    }
    # What the libraries call (the C library functions LTO compiled with the game:
    # libnds may call them from an interrupt or while a module is being read).
    # main() is where the program starts (libnds's threads.c calls it), not a
    # library service: the walk stops there.
    my @libs = grep { $U->[$_][0] eq '.text' && index($U->[$_][4], '.ltrans') < 0 } 0 .. $#$U;
    my $stops = $units_matching->('main');
    my %lib_calls;
    for my $k (keys %calls)
    {
        $lib_calls{$k} = { map { ($_ => 1) } grep { !$stops->{$_} } keys %{$calls{$k}} };
    }
    {
        my $c = closure(\@libs, \%lib_calls);
        $keep_as->($_, 'called by the libraries') for sort { $a <=> $b } grep { $cand{$_} } keys %$c;
    }
    # A name the linker script cannot tell apart from a resident one stays resident.
    my %by_secname;
    push @{$by_secname{$U->[$_][1]}}, $_ for 0 .. $#$U;
    # Functions that run together sit together, so a module read for one brings
    # its companions and not code that never runs: what play calls often, what
    # it needs now and then, what a screen open in play (inventory, pause menu)
    # runs, start-up and menus, world creation, then the rest (each in link
    # order).
    # A function the profile does not name (a lambda, a template instance, a
    # helper a later edit added or renamed) goes with the code that calls it:
    # what play code calls, to "play now and then" (never to "often": only a
    # run says that), what menus or world creation call, to theirs. Without
    # it such a function went to the rest, a module of code play never runs
    # loaded for it alone.
    my %grp;
    for my $i (0 .. $#$U)
    {
        my $bits = $prof->{normalize($U->[$i][1])} || 0;
        next unless $bits;
        $grp{$i} = ($bits & 16) ? 0 : ($bits & 8) ? 1 : ($bits & 32) ? 2 : ($bits & 1) ? 3 : ($bits & 2) ? 4 :
            ($bits & 4) ? 0 : 5;
    }
    my %inherited;
    {
        my @work = grep { $grp{$_} < 5 } sort { $a <=> $b } keys %grp;
        while (@work)
        {
            my $x = shift @work;
            my $g = $grp{$x} < 1 ? 1 : $grp{$x};
            for my $t (sort { $a <=> $b } keys %{$calls{$x} || {}})
            {
                next if !$cand{$t} || exists $keep{$t};
                next if ($prof->{normalize($U->[$t][1])} || 0);
                next if exists $grp{$t} && $grp{$t} <= $g;
                $grp{$t} = $g;
                $inherited{$t} = 1;
                push @work, $t;
            }
        }
    }
    my $group = sub { exists $grp{$_[0]} ? $grp{$_[0]} : 5 };
    my @eligible;
    for my $i (sort { $group->($a) <=> $group->($b) || $U->[$a][2] <=> $U->[$b][2] } keys %cand)
    {
        next if exists $keep{$i};
        next if grep { !$cand{$_} || exists $keep{$_} } @{$by_secname{$U->[$i][1]}};
        push @eligible, $i;
    }
    # Within a group, the code a function calls follows it: depth first from
    # the functions nothing else in the group calls (link order among them),
    # each one's callees in link order. A module read for a function then
    # brings the code that function goes on to run, not whatever the link put
    # next to it (an emulator flight's modules held a village lookup with a
    # menu title and NBT setters, a cave carver with the sheep renderer).
    my %elig = map { ($_ => 1) } @eligible;
    my %called;
    for my $x (@eligible)
    {
        for my $t (keys %{$calls{$x} || {}})
        {
            $called{$t} = 1 if $elig{$t} && $t != $x && $group->($t) == $group->($x);
        }
    }
    my (@cold, %placed);
    my $place = sub {
        my @stack = ($_[0]);
        while (@stack)
        {
            my $x = pop @stack;
            next if $placed{$x}++;
            push @cold, $x;
            my $g = $group->($x);
            push @stack, sort { $U->[$b][2] <=> $U->[$a][2] }
                grep { $elig{$_} && !$placed{$_} && $group->($_) == $g } keys %{$calls{$x} || {}};
        }
    };
    for my $g (0 .. 5)
    {
        my @in = grep { $group->($_) == $g } @eligible;
        $place->($_) for grep { !$called{$_} } @in;
        $place->($_) for @in;
    }
    die "ds_codecache: cold order lost sections\n" unless @cold == @eligible;
    my %seen;
    my $text = "/* Generated by scripts/ds_codecache.pl plan: the cold sections, in link order. */\n";
    for my $i (@cold)
    {
        my $nm = $U->[$i][1];
        next if $seen{$nm}++;
        $text .= "        *.ltrans*.o($nm)\n";
    }
    spew($out_path, $text);
    # Room for the stubs (ld/ds_arm9_cc.ld): one per cold function at most,
    # plus some for cold code that reaches resident code through a veneer.
    my %entries;
    for my $i (@cold) { $entries{$_->[0] - ($_->[0] % 2)} = 1 for @{$p->{funcs}{$i} || []}; }
    my $stub_room = scalar(keys %entries) + STUB_SPARE;
    spew(dirname($out_path) . '/cc_stubs.ld',
        sprintf("/* Generated by scripts/ds_codecache.pl plan: %d stubs of 8 bytes. */\n__cc_stub_bytes = %d;\n",
            $stub_room, $stub_room * 8));
    my $cold_bytes = 0;
    $cold_bytes += $U->[$_][3] for @cold;
    my $text_bytes = 0;
    $text_bytes += $_->[3] for @$U;
    my %why;
    $why{$keep{$_}} += $U->[$_][3] for keys %keep;
    my %first;
    $first{$why_order[$_]} = $_ for 0 .. $#why_order;
    my @reasons = sort { $why{$b} <=> $why{$a} || $first{$a} <=> $first{$b} } @why_order;
    my @inh = (0) x 6;
    $inh[$grp{$_}] += $U->[$_][3] for grep { !exists $keep{$_} } keys %inherited;
    printf "ds_codecache plan: unlisted code placed by its callers: play now and then %d KB, screens in play %d KB, " .
        "menus %d KB, world creation %d KB\n", int($inh[1] / 1024), int($inh[2] / 1024), int($inh[3] / 1024),
        int($inh[4] / 1024);
    printf "ds_codecache plan: %d of %d KB of code cold (%d sections); kept resident: %s\n",
        int($cold_bytes / 1024), int($text_bytes / 1024), scalar @cold,
        join(', ', map { sprintf('%s %d KB', $_, int($why{$_} / 1024)) } @reasons);
}

# ---------------------------------------------------------------------- build

sub MODULE_RECORD () { 20 }
sub VERSION () { 1 }
sub KIND_THUMB_BL () { 0 }
sub KIND_ARM_BRANCH () { 1 }
sub KIND_ABS_IN () { 2 }
sub STUB_RESIDENT () { 0x80000000 }
sub MAGIC () { 0x3143434f }   # 'OCC1'
my $MODULE_TARGET = defined $ENV{CC_MODULE_BYTES} && $ENV{CC_MODULE_BYTES} ne '' ? 0 + $ENV{CC_MODULE_BYTES} : 4096;

sub build
{
    my ($elf_path, $map_path, $out_elf, $out_bin, $report_path) = @_;
    my $p = Program->new($elf_path, $map_path);
    my $e = $p->{e};
    my $cold = $e->{by_name}{'.cold'};
    die "ds_codecache: no .cold section in $elf_path\n" unless $cold && $cold->{size};
    my ($C0, $C1) = ($cold->{addr}, $cold->{addr} + $cold->{size});
    my @symtab = $e->symbols();
    my %syms = map { ($_->[0] => $_->[1]) } @symtab;
    my $stubs_base = $syms{g_ccStubs};
    die "ds_codecache: no g_ccStubs/__cc_stubs_end in $elf_path\n"
        unless defined $stubs_base && defined $syms{__cc_stubs_end};
    my $max_stubs = int(($syms{__cc_stubs_end} - $stubs_base) / 8);
    my $U = $p->{units};

    # Modules: runs of consecutive cold units up to MODULE_TARGET bytes (a
    # bigger function is a module of its own).
    my @modules;
    for my $i (0 .. $#$U)
    {
        my $u = $U->[$i];
        next unless $u->[0] eq '.cold';
        if (@modules)
        {
            my $m = $modules[-1];
            if ($u->[2] + $u->[3] - $U->[$m->[0]][2] <= $MODULE_TARGET)
            {
                $m->[1] = $i;
                next;
            }
        }
        push @modules, [$i, $i];
    }
    # They cover .cold with no gaps: alignment padding belongs to the module before it.
    my @mod_lo = map { $U->[$_->[0]][2] } @modules;
    $mod_lo[0] = $C0;
    my @mod_hi = (@mod_lo[1 .. $#mod_lo], $C1);
    my $nmod = scalar @modules;
    my $module_of = sub {
        my ($a) = @_;
        return undef unless $C0 <= $a && $a < $C1;
        return bisect_right(\@mod_lo, $a) - 1;
    };
    # Each module's image is word-aligned in link space (it may repeat up to two
    # bytes of its neighbours): the runtime loads it at a word-aligned address,
    # so it moves by a multiple of 4 and Thumb literal loads and BLX still line up.
    my @img_lo = map { $_ - ($_ % 4) } @mod_lo;
    my @img_hi = map { $_ + (4 - $_ % 4) % 4 } @mod_hi;

    my $fn_value = sub {
        my ($fa, $site) = @_;
        die sprintf("ds_codecache: %08x refers inside the cold function at %08x\n", $site, $fa)
            unless exists $p->{fn_at}{$fa};
        return $p->{fn_at}{$fa}[0];
    };

    # Pass 1: what each reference becomes.
    #   ['abs', site, rtype, key]   ABS32 -> stub address
    #   ['call', site, rtype, key]  branch -> stub
    # and the relocations each module needs when it is loaded somewhere else.
    # A stub key is "m:<function value>" or "r:<resident target>".
    my @edits;
    my %fixups;    # module -> { "off kind" => [off, kind] }
    my %keys;
    my $fix = sub { my ($m, $off, $kind) = @_; $fixups{$m}{"$off $kind"} = [$off, $kind]; };
    for my $r (@{$p->{refs}})
    {
        my ($site, $rtype, $tgt, $v, $into) = @$r;
        next if $into eq 'ARM.exidx' || $into =~ /^\.ARM\.extab/;
        my $sm = $module_of->($site);
        my $via_veneer = exists $p->{veneers}{$tgt};
        my $final = $p->through_veneer($tgt);
        my $fa = $final - ($final % 2);
        my $tm = $module_of->($fa);
        if ($rtype == R_ARM_ABS32)
        {
            next unless defined $tm;
            if (defined $sm && $sm == $tm && !exists $p->{fn_at}{$fa})
            {
                $fix->($sm, $site - $img_lo[$sm], KIND_ABS_IN);     # e.g. a switch table
                next;
            }
            my $key = 'm:' . $fn_value->($fa, $site);
            $keys{$key} = 1;
            push @edits, ['abs', $site, $rtype, $key];
            next;
        }
        my $kind = $rtype == R_ARM_THM_CALL ? KIND_THUMB_BL : KIND_ARM_BRANCH;
        next if defined $tm && defined $sm && $tm == $sm && !$via_veneer;   # inside one module: it moves with it
        if (!defined $tm && !$via_veneer)
        {
            $fix->($sm, $site - $img_lo[$sm], $kind) if defined $sm;      # out to resident code
            next;
        }
        my $key;
        if (defined $tm) { $key = 'm:' . $fn_value->($fa, $site); }
        elsif (!defined $sm) { next; }                 # resident code through a resident veneer
        else { $key = "r:$final"; }                    # cold code through a veneer to resident code
        $keys{$key} = 1;
        push @edits, ['call', $site, $rtype, $key];
        $fix->($sm, $site - $img_lo[$sm], $kind) if defined $sm;
    }
    my @veneer_edits;
    for my $va (@{$p->{veneer_order}})
    {
        my $tv = $p->{veneers}{$va};
        if (!defined $module_of->($va) && defined $module_of->($tv - ($tv % 2)))
        {
            my $key = 'm:' . $fn_value->($tv - ($tv % 2), $va);
            $keys{$key} = 1;
            push @veneer_edits, [$va, $key];
        }
    }

    # Stub numbers: each module's stubs together (the runtime unhooks a module's
    # stubs when it drops it), then the resident-target ones.
    my $order = sub {
        my ($kind, $value) = split /:/, $_[0];
        return $kind eq 'm' ? (0, $module_of->($value - ($value % 2)), $value) : (1, 0, $value);
    };
    my @stub_list = sort {
        my @x = $order->($a);
        my @y = $order->($b);
        $x[0] <=> $y[0] || $x[1] <=> $y[1] || $x[2] <=> $y[2]
    } keys %keys;
    die sprintf("ds_codecache: %d stubs needed, g_ccStubs holds %d (raise STUB_SPARE)\n",
        scalar @stub_list, $max_stubs) if @stub_list > $max_stubs;
    my %index;
    $index{$stub_list[$_]} = $_ for 0 .. $#stub_list;
    my @stub_first = (0) x $nmod;
    my @stub_count = (0) x $nmod;
    for my $n (0 .. $#stub_list)
    {
        my ($kind, $value) = split /:/, $stub_list[$n];
        next unless $kind eq 'm';
        my $m = $module_of->($value - ($value % 2));
        $stub_first[$m] = $n if $stub_count[$m] == 0;
        $stub_count[$m]++;
    }

    # Pass 2: patch.
    for my $ed (@edits)
    {
        my ($what, $site, $rtype, $key) = @$ed;
        my $dest = $stubs_base + 8 * $index{$key};
        if ($what eq 'abs') { $e->w32($site, $dest); }
        elsif ($rtype == R_ARM_THM_CALL)
        {
            my ($hi, $lo) = thumb_bl_encode($site, $dest, 1);
            $e->w16($site, $hi);
            $e->w16($site + 2, $lo);
        }
        else { $e->w32($site, arm_branch_encode($site, $dest, $e->u32($site))); }
    }
    $e->w32($_->[0] + 4, $stubs_base + 8 * $index{$_->[1]}) for @veneer_edits;

    # Exception index entries of each module (the linker's cantunwind ones too).
    my $ex = $e->{by_name}{'ARM.exidx'};
    my %eh;
    for my $k (0 .. int($ex->{size} / 8) - 1)
    {
        my $a = $ex->{addr} + $k * 8;
        my ($w0, $w1) = unpack('V V', substr($e->{data}, $ex->{off} + $k * 8, 8));
        my $fa = ($a + sx($w0 & 0x7fffffff, 31)) & 0xffffffff;
        my $m = $module_of->($fa);
        next unless defined $m;
        my $word;
        if ($w1 == 1 || ($w1 & 0x80000000)) { $word = $w1; }                 # cantunwind / inline
        else
        {
            $word = ($a + 4 + sx($w1 & 0x7fffffff, 31)) & 0xffffffff;        # the extab entry
            die "ds_codecache: bad exception table entry\n" if ($word & 0x80000000) || $word == 1;
        }
        push @{$eh{$m}}, [$fa - $img_lo[$m], $word];
    }
    for my $m (keys %eh)
    {
        my @s = sort { $a->[0] <=> $b->[0] || $a->[1] <=> $b->[1] } @{$eh{$m}};
        unshift @s, [0, 1] if $s[0][0] != 0;
        $eh{$m} = \@s;
    }

    # The blob.
    my $header_size = 64;
    my $mod_table = $header_size;
    my $stub_table = $mod_table + $nmod * MODULE_RECORD;
    my $data_off = $stub_table + @stub_list * 4;
    $data_off += (512 - $data_off % 512) % 512;
    my $blob = "\0" x $data_off;
    my $biggest = 0;
    for my $m (0 .. $nmod - 1)
    {
        my ($lo, $hi) = ($img_lo[$m], $img_hi[$m]);
        my $code = substr($e->{data}, $e->file_off($lo), $hi - $lo);
        my @fx = sort { $a->[0] <=> $b->[0] || $a->[1] <=> $b->[1] } values %{$fixups{$m} || {}};
        my @ehm = @{$eh{$m} || []};
        die "ds_codecache: module $m has too many relocations\n" if @fx > 0xffff || @ehm > 0xffff;
        # Each module starts a 512-byte sector of the blob (and so of the .nds
        # file, whose blob starts one): DsiCodeCache.cpp's load() reads it in
        # whole sectors, one SD/card read where an unaligned one took three
        # (FatFs reads the partial first sector at the seek and the partial
        # last one through its buffer, one sector call each).
        $blob .= "\0" x ((512 - length($blob) % 512) % 512);
        my $start = length $blob;
        $blob .= $code;
        $blob .= pack('V', ($_->[0] << 2) | $_->[1]) for @fx;
        $blob .= pack('V V', $_->[0], $_->[1]) for @ehm;
        substr($blob, $mod_table + $m * MODULE_RECORD, MODULE_RECORD,
            pack('V V V v v v v', $lo - $C0, $start, $hi - $lo, scalar @fx, scalar @ehm, $stub_first[$m], $stub_count[$m]));
        my $size = ($hi - $lo) + 4 * @fx + 8 * @ehm;
        $biggest = $size if $size > $biggest;
    }
    # The last module's whole-sector read stays inside the blob.
    $blob .= "\0" x ((512 - length($blob) % 512) % 512);
    # A stub map word is module << offset_bits | offset | thumb.
    my $widest = 0;
    for my $m (0 .. $nmod - 1) { my $w = $img_hi[$m] - $img_lo[$m]; $widest = $w if $w > $widest; }
    my $offset_bits = bit_length($widest);
    $offset_bits = 12 if $offset_bits < 12;
    die sprintf("ds_codecache: %d modules of up to %d bytes do not fit the stub map\n", $nmod, 1 << $offset_bits)
        if $nmod >= (1 << (31 - $offset_bits));
    for my $n (0 .. $#stub_list)
    {
        my ($kind, $value) = split /:/, $stub_list[$n];
        my $word;
        if ($kind eq 'r') { $word = STUB_RESIDENT | ($value & 0x7fffffff); }
        else
        {
            my $va = $value - ($value % 2);
            my $m = $module_of->($va);
            my $off = $va - $img_lo[$m];
            die "ds_codecache: stub offset too wide\n" unless $off < (1 << $offset_bits);
            $word = ($m << $offset_bits) | $off | ($value % 2);
        }
        substr($blob, $stub_table + $n * 4, 4, pack('V', $word));
    }
    my $build_id = crc32(substr($blob, $header_size)) || 1;
    substr($blob, 0, 48, pack('V12', MAGIC, VERSION, $build_id, $nmod, scalar @stub_list, $C0,
        $mod_table, $stub_table, $data_off, length $blob, $biggest, $offset_bits));
    spew($out_bin, $blob);

    # The stubs as the program starts: a dynamic one goes to the miss handler,
    # one for resident code jumps there (g_ccStubs is initialised data).
    my $miss = $syms{__cc_miss};
    for my $n (0 .. $#stub_list)
    {
        my ($kind, $value) = split /:/, $stub_list[$n];
        my $at = $stubs_base + 8 * $n;
        if ($kind eq 'r')
        {
            $e->w32($at, 0xe51ff004);                    # ldr pc, [pc, #-4]
            $e->w32($at + 4, $value);
        }
        else
        {
            $e->w32($at, 0xe1a0c00f);                    # mov ip, pc
            $e->w32($at + 4, 0xea000000 | ((($miss - ($at + 12)) >> 2) & 0xffffff));   # b __cc_miss
        }
    }
    # The runtime's view of it.
    $e->w32($syms{g_ccBuildId}, $build_id);
    $e->w32($syms{g_ccStubCount}, scalar @stub_list);
    # .cold leaves the loadable image: its segment becomes PT_NULL and the
    # section loses SHF_ALLOC, so ndstool never sees it.
    for my $k (0 .. $e->{e_phnum} - 1)
    {
        my $o = $e->{e_phoff} + $k * 32;
        my ($p_type, $p_off, $p_vaddr) = unpack('V V V', substr($e->{data}, $o, 12));
        substr($e->{data}, $o, 4, pack('V', 0)) if $p_type == 1 && $p_vaddr == $C0;
    }
    substr($e->{data}, $e->{e_shoff} + $cold->{idx} * 40 + 8, 4, pack('V', $cold->{flags} & ~2 & 0xffffffff));
    spew($out_elf, $e->{data});

    my $msg = sprintf('ds_codecache build: %d KB of cold code in %d modules (largest %d B), %d stubs (%d KB, room for %d), '
        . '%d references to stubs', int(($C1 - $C0) / 1024), $nmod, $biggest, scalar @stub_list,
        int(@stub_list * 8 / 1024), $max_stubs, @edits + @veneer_edits);
    print "$msg\n";
    if ($report_path)
    {
        my $rep = "$msg\n";
        for my $m (0 .. $nmod - 1)
        {
            my ($a, $b) = @{$modules[$m]};
            $rep .= sprintf("module %d %08x %d: %s\n", $m, $mod_lo[$m], $mod_hi[$m] - $mod_lo[$m],
                join(' ', map { $U->[$_][1] } $a .. $b));
        }
        for my $n (0 .. $#stub_list)
        {
            my ($kind, $value) = split /:/, $stub_list[$n];
            my $f = $p->{fn_at}{$value - ($value % 2)};
            $rep .= sprintf("stub %d %08x %s\n", $n, $stubs_base + 8 * $n, $f ? $f->[1] : '?');
        }
        spew($report_path, $rep);
    }
}

# --------------------------------------------------------------------- append

sub append_blob
{
    my ($rom_path, $blob_path, $elf_path) = @_;
    my $rom = slurp($rom_path);
    my $blob = slurp($blob_path);
    my $e = Elf->new($elf_path);
    my %syms = map { ($_->[0] => $_->[1]) } $e->symbols();
    my ($arm9_off, $arm9_entry, $arm9_ram, $arm9_size) = unpack('V4', substr($rom, 0x20, 16));
    my $a = $syms{g_ccRomOffset};
    die "ds_codecache: g_ccRomOffset is not in the ARM9 binary\n"
        unless defined $a && $arm9_ram <= $a && $a < $arm9_ram + $arm9_size;
    my $start = length $rom;
    $start += (512 - $start % 512) % 512;
    $rom .= "\0" x ($start - length $rom);
    $rom .= $blob;
    substr($rom, $arm9_off + $a - $arm9_ram, 4, pack('V', $start));
    my $used = length $rom;
    substr($rom, 0x80, 4, pack('V', $used));
    my $cap = 0;
    $cap++ while ((128 * 1024) << $cap) < $used;
    substr($rom, 0x14, 1, chr($cap));
    my $crc = 0xffff;
    for my $b (unpack('C*', substr($rom, 0, 0x15e)))
    {
        $crc ^= $b;
        for (1 .. 8) { $crc = ($crc & 1) ? (($crc >> 1) ^ 0xa001) : ($crc >> 1); }
    }
    substr($rom, 0x15e, 2, pack('v', $crc));
    spew($rom_path, $rom);
    printf "ds_codecache append: %d KB blob at 0x%x of %s\n", int(length($blob) / 1024), $start, basename($rom_path);
}

# -------------------------------------------------------------------- profile

# Merges a profiling run (the debugger's dump of g_ccUse, one byte of phase bits
# per module, and of g_ccIntervals) into out_path: phase bits per section. With
# iv_path, play (bit 2) counts only for modules that ran in at least min_share
# of the play intervals (and two of them); the others are marked bit 3 (now and
# then). iv_path '-' marks all of a run's play as now and then.
sub profile
{
    my ($report_path, $use_path, $out_path, $iv_path, $min_share) = @_;
    my @use = unpack('C*', slurp($use_path));
    my $iv;
    if (defined $iv_path && $iv_path eq '-') { $iv = []; }     # no intervals: play counts as now and then
    elsif (defined $iv_path) { $iv = [unpack('v*', slurp($iv_path))]; }
    my $share = defined $min_share ? 0 + $min_share : 0;
    my $total = 0;
    if ($iv) { for (@$iv) { $total = $_ if $_ > $total; } }
    my %prof = read_profile($out_path);
    my $added = 0;
    for my $line (text_lines($report_path))
    {
        next unless $line =~ /^module /;
        my @parts = split ' ', $line;
        my $m = 0 + $parts[1];
        next if $m >= @use || !$use[$m];
        my $bits = $use[$m] & 7;
        if (($bits & 4) && $iv)
        {
            my $need = $share * $total;
            $need = 2 if $need < 2;
            $bits = ($bits & ~4 & 0xff) | 8 if !@$iv || $iv->[$m] < $need;
        }
        for my $x (@parts[4 .. $#parts])
        {
            $x = normalize($x);
            $added++ unless exists $prof{$x};
            $prof{$x} = ($prof{$x} || 0) | $bits;
        }
    }
    write_profile($out_path, \%prof);
    printf "ds_codecache profile: %d sections (%d new); play %d, now and then %d\n", scalar keys %prof, $added,
        scalar(grep { $_ & 4 } values %prof), scalar(grep { $_ & 8 } values %prof);
}

sub read_profile
{
    my ($path) = @_;
    my %prof;
    return %prof unless -e $path;
    for my $l (text_lines($path))
    {
        $l =~ s/#.*//s;
        $l =~ s/^\s+|\s+$//g;
        next if $l eq '';
        my ($b, $n) = split ' ', $l, 2;
        $n = normalize($n);
        $prof{$n} = ($prof{$n} || 0) | ($b =~ /^0x/i ? hex($b) : 0 + $b);
    }
    return %prof;
}

sub write_profile
{
    my ($path, $prof) = @_;
    # Play beats "now and then" from another run.
    for my $x (keys %$prof) { $prof->{$x} &= ~24 & 0xff if $prof->{$x} & 4; }
    my $text = "# Plain DS code cache profile (scripts/ds_codecache.pl profile): the phases\n"
        . "# each section ran in: 1 start-up and menus, 2 world creation, 4 play (stays\n"
        . "# in RAM), 8 play now and then, 16 play often (cold, packed first), 32 a\n"
        . "# screen open in play (cold, packed after play's).\n"
        . "# Clone numbers are dropped from the names.\n";
    $text .= "$prof->{$_} $_\n" for sort keys %$prof;
    spew($path, $text);
}

# See `stubs` at the top: a test build's per-stub miss counts during play.
sub stub_profile
{
    my ($report_path, $miss_path, $out_path, $min, $often, $kb, $elf_path) = @_;
    $min = defined $min ? 0 + $min : 1;
    $often = defined $often ? 0 + $often : 30;
    my %size;
    if (defined $elf_path)
    {
        for my $s (Elf->new($elf_path)->symbols())
        {
            $size{$s->[0]} = $s->[2] if $s->[3] == 2;   # STT_FUNC
        }
    }
    my @hot;
    my @miss = unpack('v*', slurp($miss_path));
    my %prof = read_profile($out_path);
    my ($added, $marked, $bytes) = (0, 0, 0);
    for my $line (text_lines($report_path))
    {
        next unless $line =~ /^stub (\d+) \S+ (\S+)/;
        my ($i, $name) = ($1, $2);
        next if $i >= @miss || $miss[$i] < $min;
        my $x = normalize(".text.$name");
        my $b = $prof{$x} || 0;
        next if $b & 4;
        $added++ unless exists $prof{$x};
        $marked++ unless $b & 24;
        $prof{$x} = $b | ($miss[$i] >= $often ? 16 : 8);
        push @hot, [$miss[$i], $size{$name} || 0, $x];
    }
    if ($kb)
    {
        my ($bytes, $count) = (0, 0);
        my $per_byte = sub { $_[0][0] / ($_[0][1] > 16 ? $_[0][1] : 16) };
        for my $h (sort { $per_byte->($b) <=> $per_byte->($a) || $a->[2] cmp $b->[2] } grep { $_->[1] > 0 } @hot)
        {
            last if $bytes + $h->[1] > $kb * 1024;
            $bytes += $h->[1];
            ++$count;
            $prof{$h->[2]} |= 4;
        }
        printf "ds_codecache stubs: %d functions (%d bytes) go resident\n", $count, $bytes;
    }
    write_profile($out_path, \%prof);
    printf "ds_codecache stubs: %d functions newly marked (%d new sections); play often %d, now and then %d\n",
        $marked, $added, scalar(grep { $_ & 16 } values %prof), scalar(grep { ($_ & 24) == 8 } values %prof);
}

# See `stubsgui` at the top: the stub misses of a test build's play with a
# screen open (g_ccStubMissesGui), marked 32 unless play itself needs them.
sub stub_profile_gui
{
    my ($report_path, $miss_path, $out_path, $min) = @_;
    $min = defined $min ? 0 + $min : 1;
    my @miss = unpack('v*', slurp($miss_path));
    my %prof = read_profile($out_path);
    my ($added, $marked) = (0, 0);
    for my $line (text_lines($report_path))
    {
        next unless $line =~ /^stub (\d+) \S+ (\S+)/;
        my ($i, $name) = ($1, $2);
        next if $i >= @miss || $miss[$i] < $min;
        my $x = normalize(".text.$name");
        my $b = $prof{$x} || 0;
        next if $b & (4 | 8 | 16 | 32);
        $added++ unless exists $prof{$x};
        $marked++;
        $prof{$x} = $b | 32;
    }
    write_profile($out_path, \%prof);
    printf "ds_codecache stubsgui: %d functions newly marked (%d new sections); screens in play %d\n",
        $marked, $added, scalar(grep { $_ & 32 } values %prof);
}

# ----------------------------------------------------------------------- main

my @a = @ARGV;
my $cmd = shift @a // '';
if ($cmd eq 'plan' && (@a == 4 || @a == 5)) { plan(@a); }
elsif ($cmd eq 'build' && (@a == 4 || @a == 5)) { build(@a); }
elsif ($cmd eq 'append' && @a == 3) { append_blob(@a); }
elsif ($cmd eq 'profile' && (@a >= 3 && @a <= 5)) { profile(@a); }
elsif ($cmd eq 'stubs' && (@a >= 3 && @a <= 7)) { stub_profile(@a); }
elsif ($cmd eq 'stubsgui' && (@a >= 3 && @a <= 4)) { stub_profile_gui(@a); }
else
{
    print STDERR "usage: perl ds_codecache.pl plan|build|append|profile|stubs|stubsgui ... (see the comment at the top)\n";
    exit 2;
}
