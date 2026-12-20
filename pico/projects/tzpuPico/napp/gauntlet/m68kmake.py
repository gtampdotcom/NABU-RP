#!/usr/bin/python
# license:BSD-3-Clause
# copyright-holders:Olivier Galibert, Karl Stenerud
#
# MAME's m68kmake.py (src/devices/cpu/m68000), made to write C for the 68010 alone: the handlers, and the
# tables of which handler and how many cycles for each of the 65536 opcodes, worked out here rather than at
# start-up, so that they can stay in flash.
#
#   python m68kmake.py m68k_in.lst m68kops.inl [m68k_hot.txt]
#
# The handlers named in m68k_hot.txt (those a board's programs use) are M68K_HOT, the rest M68K_OP.

import sys
import copy

CPU_000 = 0
CPU_070 = 1
CPU_010 = 2
CPU_020 = 3
CPU_030 = 4
CPU_040 = 5
CPU_FSCPU32 = 6
CPU_COLDFIRE = 7
CPU_COUNT = 8

cpu_names = '071234fc'

cc_table_up = [ "T", "F", "HI", "LS", "CC", "CS", "NE", "EQ", "VC", "VS", "PL", "MI", "GE", "LT", "GT", "LE" ]
cc_table_dn = [ "t", "f", "hi", "ls", "cc", "cs", "ne", "eq", "vc", "vs", "pl", "mi", "ge", "lt", "gt", "le" ]

ea_cycle_table = {
    'none' : [[ 0,  0,  0], [ 0,  0,  0], [ 0,  0,  0], [ 0,  0,  0], [ 0,  0,  0], [ 0,  0,  0], [ 0,  0,  0], [ 0,  0,  0]],
    'ai'   : [[ 0,  4,  8], [ 0,  4,  8], [ 0,  4,  8], [ 0,  4,  4], [ 0,  4,  4], [ 0,  4,  4], [ 0,  4,  4], [ 0,  0,  0]],
    'pi'   : [[ 0,  4,  8], [ 0,  4,  8], [ 0,  4,  8], [ 0,  4,  4], [ 0,  4,  4], [ 0,  4,  4], [ 0,  4,  4], [ 0,  0,  0]],
    'pi7'  : [[ 0,  4,  8], [ 0,  4,  8], [ 0,  4,  8], [ 0,  4,  4], [ 0,  4,  4], [ 0,  4,  4], [ 0,  4,  4], [ 0,  0,  0]],
    'pd'   : [[ 0,  6, 10], [ 0,  6, 10], [ 0,  6, 10], [ 0,  5,  5], [ 0,  5,  5], [ 0,  5,  5], [ 0,  5,  5], [ 0,  0,  0]],
    'pd7'  : [[ 0,  6, 10], [ 0,  6, 10], [ 0,  6, 10], [ 0,  5,  5], [ 0,  5,  5], [ 0,  5,  5], [ 0,  5,  5], [ 0,  0,  0]],
    'di'   : [[ 0,  8, 12], [ 0,  8, 12], [ 0,  8, 12], [ 0,  5,  5], [ 0,  5,  5], [ 0,  5,  5], [ 0,  5,  5], [ 0,  0,  0]],
    'ix'   : [[ 0, 10, 14], [ 0, 10, 14], [ 0, 10, 14], [ 0,  7,  7], [ 0,  7,  7], [ 0,  7,  7], [ 0,  7,  7], [ 0,  0,  0]],
    'aw'   : [[ 0,  8, 12], [ 0,  8, 12], [ 0,  8, 12], [ 0,  4,  4], [ 0,  4,  4], [ 0,  4,  4], [ 0,  4,  4], [ 0,  0,  0]],
    'al'   : [[ 0, 12, 16], [ 0, 12, 16], [ 0, 12, 16], [ 0,  4,  4], [ 0,  4,  4], [ 0,  4,  4], [ 0,  4,  4], [ 0,  0,  0]],
    'pcdi' : [[ 0,  8, 12], [ 0,  8, 12], [ 0,  8, 12], [ 0,  5,  5], [ 0,  5,  5], [ 0,  5,  5], [ 0,  5,  5], [ 0,  0,  0]],
    'pcix' : [[ 0, 10, 14], [ 0, 10, 14], [ 0, 10, 14], [ 0,  7,  7], [ 0,  7,  7], [ 0,  7,  7], [ 0,  7,  7], [ 0,  0,  0]],
    'i'    : [[ 0,  4,  8], [ 0,  4,  8], [ 0,  4,  8], [ 0,  2,  4], [ 0,  2,  4], [ 0,  2,  4], [ 0,  2,  4], [ 0,  0,  0]],
}

jmp_jsr_cycle_table = { 'none': 0, 'ai': 4, 'pi': 0, 'pi7': 0, 'pd': 0, 'pd7': 0, 'di': 6, 'ix': 10, 'aw': 6, 'al': 8, 'pcdi': 6, 'pcix': 10, 'i': 0 }
lea_cycle_table = { 'none': 0, 'ai': 4, 'pi': 0, 'pi7': 0, 'pd': 0, 'pd7': 0, 'di': 8, 'ix': 12, 'aw': 8, 'al': 12, 'pcdi': 8, 'pcix': 12, 'i': 0 }
pea_cycle_table = { 'none': 0, 'ai': 6, 'pi': 0, 'pi7': 0, 'pd': 0, 'pd7': 0, 'di': 10, 'ix': 14, 'aw': 10, 'al': 14, 'pcdi': 10, 'pcix': 14, 'i': 0 }
movem_cycle_table = { 'none': 0, 'ai': 0, 'pi': 0, 'pi7': 0, 'pd': 0, 'pd7': 0, 'di': 4, 'ix': 6, 'aw': 4, 'al': 8, 'pcdi': 0, 'pcix': 0, 'i': 0 }

moves_cycle_table = {
    'none' : [ 0,  0,  0], 'ai'   : [ 0,  4,  6], 'pi'   : [ 0,  4,  6], 'pi7'  : [ 0,  4,  6],
    'pd'   : [ 0,  6, 12], 'pd7'  : [ 0,  6, 12], 'di'   : [ 0, 12, 16], 'ix'   : [ 0, 16, 20],
    'aw'   : [ 0, 12, 16], 'al'   : [ 0, 16, 20], 'pcdi' : [ 0,  0,  0], 'pcix' : [ 0,  0,  0], 'i'    : [ 0,  0,  0],
}

clr_cycle_table = {
    'none' : [ 0,  0,  0], 'ai'   : [ 0,  4,  6], 'pi'   : [ 0,  4,  6], 'pi7'  : [ 0,  4,  6],
    'pd'   : [ 0,  6,  8], 'pd7'  : [ 0,  6,  8], 'di'   : [ 0,  8, 10], 'ix'   : [ 0, 10, 14],
    'aw'   : [ 0,  8, 10], 'al'   : [ 0, 10, 14], 'pcdi' : [ 0,  0,  0], 'pcix' : [ 0,  0,  0], 'i'    : [ 0,  0,  0],
}

ea_info_table = {
    'none' : [ '',       0x00, 0x00 ],
    'ai'   : [ 'AY_AI',  0x38, 0x10 ],
    'pi'   : [ 'AY_PI',  0x38, 0x18 ],
    'pi7'  : [ 'A7_PI',  0x3f, 0x1f ],
    'pd'   : [ 'AY_PD',  0x38, 0x20 ],
    'pd7'  : [ 'A7_PD',  0x3f, 0x27 ],
    'di'   : [ 'AY_DI',  0x38, 0x28 ],
    'ix'   : [ 'AY_IX',  0x38, 0x30 ],
    'aw'   : [ 'AW',     0x3f, 0x38 ],
    'al'   : [ 'AL',     0x3f, 0x39 ],
    'pcdi' : [ 'PCDI',   0x3f, 0x3a ],
    'pcix' : [ 'PCIX',   0x3f, 0x3b ],
    'i'    : [ 'I',      0x3f, 0x3c ],
}


class Opcode:
    def __init__(self, line):
        entries = line.split()
        self.op_value = int(entries[0], 16)
        self.op_mask = int(entries[1], 16)
        self.name = entries[2]
        self.size = entries[3]
        self.ea_allowed = entries[4]
        self.priv = [None] * CPU_COUNT
        self.cycles = [None] * CPU_COUNT
        for i in range(5, len(entries)):
            parts = entries[i].split(':')
            ci = parts[1]
            priv = ci[len(ci)-1:] == 'p'
            if priv:
                ci = ci[:len(ci)-1]
            cycles = int(ci)
            for c in parts[0]:
                cpu = cpu_names.index(c)
                self.cycles[cpu] = cycles
                self.priv[cpu] = priv
        self.body = ''

    def append(self, line):
        self.body += line + '\n'

    def generate(self, handlers):
        if self.name == 'bcc' or self.name == 'scc' or self.name == 'dbcc' or self.name == 'trapcc':
            self.cc_variants(handlers)
        else:
            self.ea_variants(handlers)

    def ea_variants(self, handlers):
        ea_allowed = self.ea_allowed
        if ea_allowed == '.':
            handlers.append(OpcodeHandler(self, 'none'))
            return
        if 'A' in ea_allowed[0]:
            handlers.append(OpcodeHandler(self, 'ai'))
        if '+' in ea_allowed:
            handlers.append(OpcodeHandler(self, 'pi'))
            if self.size == 'b':
                handlers.append(OpcodeHandler(self, 'pi7'))
        if '-' in ea_allowed:
            handlers.append(OpcodeHandler(self, 'pd'))
            if self.size == 'b':
                handlers.append(OpcodeHandler(self, 'pd7'))
        if 'D' in ea_allowed:
            handlers.append(OpcodeHandler(self, 'di'))
        if 'X' in ea_allowed:
            handlers.append(OpcodeHandler(self, 'ix'))
        if 'W' in ea_allowed:
            handlers.append(OpcodeHandler(self, 'aw'))
        if 'L' in ea_allowed:
            handlers.append(OpcodeHandler(self, 'al'))
        if 'd' in ea_allowed:
            handlers.append(OpcodeHandler(self, 'pcdi'))
        if 'x' in ea_allowed:
            handlers.append(OpcodeHandler(self, 'pcix'))
        if 'I' in ea_allowed:
            handlers.append(OpcodeHandler(self, 'i'))

    def cc_variants(self, handlers):
        bname = self.name[:-2]
        for cc in range(2, 16):
            op = copy.copy(self)
            op.name = bname + cc_table_dn[cc]
            op.body = self.body.replace('M68KMAKE_CC', 'COND_%s()' % cc_table_up[cc]).replace('M68KMAKE_NOT_CC', 'COND_NOT_%s()' % cc_table_up[cc])
            op.op_mask |= 0x0f00
            op.op_value = (op.op_value & 0xf0ff) | (cc << 8)
            op.ea_variants(handlers)

class OpcodeHandler:
    def __init__(self, op, ea_mode):
        self.cycles = [None]*CPU_COUNT
        size_order = 0 if op.size == '.' else 1 if op.size == 'b' or op.size == 'w' else 2
        for i in range(0, CPU_COUNT):
            if op.cycles[i] == None:
                continue
            if i == CPU_010 and op.name == 'moves':
                self.cycles[i] = op.cycles[i] + moves_cycle_table[ea_mode][size_order]
            elif i == CPU_010 and op.name == 'clr':
                self.cycles[i] = op.cycles[i] + clr_cycle_table[ea_mode][size_order]
            elif (i == CPU_000 or i == CPU_070)  and (ea_mode == 'i' or ea_mode == 'none') and op.size == 'l' and ((op.cycles[i] == 6 and (op.name == 'add' or op.name == 'and' or op.name == 'or' or op.name == 'sub')) or op.name == 'adda' or op.name == 'suba'):
                self.cycles[i] = op.cycles[i] + ea_cycle_table[ea_mode][i][size_order] + 2
            elif i < CPU_020 and (op.name == 'jmp' or op.name == 'jsr'):
                self.cycles[i] = op.cycles[i] + jmp_jsr_cycle_table[ea_mode]
            elif i < CPU_020 and op.name == 'lea':
                self.cycles[i] = op.cycles[i] + lea_cycle_table[ea_mode]
            elif i < CPU_020 and op.name == 'pea':
                self.cycles[i] = op.cycles[i] + pea_cycle_table[ea_mode]
            elif i < CPU_020 and op.name == 'movem':
                self.cycles[i] = op.cycles[i] + movem_cycle_table[ea_mode]
            else:
                self.cycles[i] = op.cycles[i] + ea_cycle_table[ea_mode][i][size_order]
        self.op_value = op.op_value | ea_info_table[ea_mode][2]
        self.op_mask  = op.op_mask  | ea_info_table[ea_mode][1]
        self.function_name = 'x%04x_%s%s%s_' % (self.op_value, op.name, '' if op.size == '.' else '_' + op.size, '' if ea_mode == 'none' else '_' + ea_mode)
        for i in range(0, CPU_COUNT):
            if self.cycles[i] != None:
                self.function_name += cpu_names[i]
        self.bits = 0
        for i in range(0, 16):
            if (self.op_mask & (1 << i)) != 0:
                self.bits += 1
        if ea_mode != 'none':
            n = ea_info_table[ea_mode][0]
            body = op.body
            body = body.replace('M68KMAKE_GET_EA_AY_8', 'EA_%s_8()' % n)
            body = body.replace('M68KMAKE_GET_EA_AY_16', 'EA_%s_16()' % n)
            body = body.replace('M68KMAKE_GET_EA_AY_32', 'EA_%s_32()' % n)
            body = body.replace('M68KMAKE_GET_OPER_AY_8', 'OPER_%s_8()' % n)
            body = body.replace('M68KMAKE_GET_OPER_AY_16', 'OPER_%s_16()' % n)
            body = body.replace('M68KMAKE_GET_OPER_AY_32', 'OPER_%s_32()' % n)
            self.body = body
        else:
            self.body = op.body

def main(argv):
    if len(argv) not in (3, 4):
        print('Usage:\n%s m68k_in.lst m68kops.inl' % argv[0])
        return 1

    opcodes = []
    cur = None
    for line in open(argv[1], 'r'):
        line = line.rstrip()
        if line == '' or line[0] == ' ' or line[0] == '\t':
            if cur != None:
                cur.append(line)
        elif line[0] != '#':
            cur = Opcode(line)
            opcodes.append(cur)

    handlers = []
    for op in opcodes:
        op.generate(handlers)

    # Only those of the 68010, in MAME's order: fewer mask bits first, so that the more particular win.
    handlers = [h for h in handlers if h.cycles[CPU_010] != None]
    handlers.sort(key = lambda h: "%02d %04x %04x" % (h.bits, h.op_mask, h.op_value))

    illegal = None
    for i, h in enumerate(handlers):
        if h.function_name.startswith('x4afc_illegal_'):
            illegal = i
    state = [illegal] * 0x10000
    cycles = [0] * 0x10000
    for i, h in enumerate(handlers):
        mask = h.op_mask
        extra = 0
        while True:
            state[h.op_value | extra] = i
            cycles[h.op_value | extra] = h.cycles[CPU_010]
            extra = ((extra | mask) + 1) & ~mask & 0xffff
            if extra == 0:
                break

    hot = set(l.strip() for l in open(argv[3])) if len(argv) > 3 else set()
    f = open(argv[2], 'w')
    f.write('// Made by m68kmake.py from m68k_in.lst (MAME, BSD-3-Clause; Olivier Galibert, Karl Stenerud). Do not edit.\n\n')
    for h in handlers:
        f.write('static void %s(void);\n' % h.function_name)
    f.write('\n')
    # MAME's callbacks, none of which this board has.
    plain = [
        ('CPU_TYPE_IS_010_LESS() && !m_tas_write_callback.isnull()', '0'),
        ('(m_tas_write_callback)(ea, dst | 0x80);', ';'),
        ('!m_cmpild_instr_callback.isnull()', '0'),
        ('(m_cmpild_instr_callback)(m_ir & 7, src);', ';'),
        ('!m_rte_instr_callback.isnull()', '0'),
        ('(m_rte_instr_callback)(1);', ';'),
        ('(void)m_cpu_space->read_word(0x000000, 0xffff);', ''),
        ('m_reset_cb(1);', ''),
        ('m_reset_cb(0);', ''),
        ('m68k_reset_peripherals();', ''),
    ]
    for h in handlers:
        body = h.body
        for a, b in plain:
            body = body.replace(a, b)
        f.write('static void %s(%s)(void)\n{\n%s}\n' % ('M68K_HOT' if h.function_name in hot else 'M68K_OP', h.function_name, body))
    f.write('\nstatic void (* const m68k_handler[%d])(void) =\n{\n' % len(handlers))
    for h in handlers:
        f.write('\t%s,\n' % h.function_name)
    f.write('};\n\n')
    f.write('static const uint16_t m68k_state[0x10000] =\n{\n')
    for i in range(0, 0x10000, 16):
        f.write('\t' + ','.join('%d' % s for s in state[i:i+16]) + ',\n')
    f.write('};\n\n')
    f.write('static const uint8_t m68k_cycles[0x10000] =\n{\n')
    for i in range(0, 0x10000, 32):
        f.write('\t' + ','.join('%d' % c for c in cycles[i:i+32]) + ',\n')
    f.write('};\n')
    f.close()
    print('%d handlers, illegal is %d' % (len(handlers), illegal))
    return 0

if __name__ == '__main__':
    sys.exit(main(sys.argv))
