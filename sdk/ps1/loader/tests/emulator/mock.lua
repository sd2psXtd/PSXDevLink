jit.off()
local ffi = require('ffi')
local trace = assert(io.open('trace.log','w'))
trace:setvbuf('no')
trace:write('lua started\n')
local band, bxor, rshift = bit.band, bit.bxor, bit.rshift
local function unhex(value)
    return (value:gsub('..', function(pair) return string.char(tonumber(pair, 16)) end))
end
-- fixed input --

local test_cartridge = TESTING_CARTRIDGE
local scenario = SCENARIO
local shell_sp, shell_ra
local cartridge_entered = false
local midboot_address = MIDBOOT_ADDRESS
local midboot_entered = false

local function u16(s, i)
    return s:byte(i) + 256 * s:byte(i + 1)
end

local function u32(s, i)
    return u16(s, i) + 65536 * u16(s, i + 2)
end

local function word(x)
    return string.char(band(x, 255), band(rshift(x, 8), 255))
end

local function dword(x)
    return word(x) .. word(rshift(x, 16))
end

local crc_table = {}
for i = 0, 255 do
    local state = i
    for _ = 1, 8 do
        if band(state, 1) ~= 0 then
            state = bxor(rshift(state, 1), 0xedb88320)
        else
            state = rshift(state, 1)
        end
    end
    crc_table[i] = state
end

local function crc32(s)
    local state = -1
    for i = 1, #s do
        state = bxor(rshift(state, 8), crc_table[band(bxor(state, s:byte(i)), 255)])
    end
    return bit.bnot(state)
end

-- Adapter model: the responder side of the DevLink link (docs: PSXDevLink
-- docs/protocol.md). Host messages are sent stop-and-wait (resent until
-- acknowledged; a request also waits for its response); console frames are
-- acknowledged cumulatively. Window 8, receive limit 235.
local char = string.char
local session, hello_reply = 0, false
local next_rx, has_ack = 0, false
local acked, waiting = 0, nil   -- messages acknowledged; request awaiting a response
local console_window = 0
local responses = 0

local function frame(kind, seq, ackv, flags, window, payload)
    local body = 'DL' .. char(1, kind) .. dword(session) .. word(seq) .. word(ackv)
                 .. word(#payload) .. char(flags, window) .. payload
    return '\255' .. body .. dword(crc32(body))
end

local function next_frame()
    if session == 0 then
        return frame(0, 0, 0, 0, 0, '')
    end
    if hello_reply then
        hello_reply = false
        return frame(1, 0, 0, 0, 8, word(235))
    end
    local kind, flags, ackv = 0, 0, 0
    if has_ack then
        kind, flags, ackv = 3, 1, next_rx - 1
    end
    local index = acked + 1
    if not waiting and messages[index] and console_window > 0 then
        return frame(2, index - 1, ackv, flags, 8, messages[index][3])
    end
    return frame(kind, 0, ackv, flags, 8, '')
end

local function read_frame(s)
    assert(s:byte(1) == 0x8d and s:sub(2, 4) == 'DL\1', 'console frame header')
    local length = u16(s, 14)
    assert(dword(crc32(s:sub(2, 17 + length))) == s:sub(18 + length, 21 + length), 'console CRC')
    local kind, id = s:byte(5), u32(s, 6)
    local seq, ackv, flags, window = u16(s, 10), u16(s, 12), s:byte(16), s:byte(17)
    if kind == 1 then
        if id ~= session then
            session, next_rx, has_ack = id, 0, false
        end
        hello_reply = true
        console_window = window
        return
    end
    if id ~= session then return end
    console_window = window
    if band(flags, 1) ~= 0 and ackv + 1 > acked and ackv + 1 <= #messages then
        for index = acked + 1, ackv + 1 do
            if messages[index][2] == 0 then waiting = index end
        end
        acked = ackv + 1
    end
    if kind == 2 and seq == band(next_rx, 0xffff) then
        next_rx, has_ack = next_rx + 1, true
        local packet = s:sub(18, 17 + length)
        local command, pkind = u16(packet, 1), packet:byte(3)
        if pkind == 1 then
            assert(waiting, 'unexpected response')
            local message = messages[waiting]
            assert(command == message[1] and u32(packet, 5) == waiting and u32(packet, 9) == 1)
            assert(packet:byte(4) == 0, string.format('status %d for %04x', packet:byte(4), command))
            print(string.format('DEVLINK_REPLY=%04x', command))
            waiting, responses = nil, responses + 1
        elseif pkind == 2 and command == 0x200 then
            for line in packet:sub(13):gmatch('[^\n]+') do print('TTY: ' .. line) end
        end
    end
end

local regs = PCSX.getRegisters()
local ram = PCSX.getMemPtr()
local function ptr(a)
    return ram + band(tonumber(a), 0x1fffff)
end

local function checked(fn)
    return function()
        local ok, err = pcall(fn)
        if not ok then
            trace:write('ERROR ' .. tostring(err) .. '\n')
            print('DEVLINK_HARNESS_ERROR: ' .. tostring(err))
            PCSX.quit(2)
        end
        return true
    end
end

devlink_breakpoints = {}
local baud, fastest = 0x88, 0x20
local expected_responses = 0
for _, message in ipairs(messages) do
    if message[2] == 0 then expected_responses = expected_responses + 1 end
end
local adapter_slot, empty_slot_seen = ADAPTER_SLOT, false
if test_cartridge then
    devlink_breakpoints[0] = PCSX.addBreakpoint(0x1f000100, 'Exec', 4, '', checked(function()
        cartridge_entered = true
        print('DEV0_PREBOOT_ENTERED')
    end))
end
if test_cartridge and midboot_address ~= 0 then
    devlink_breakpoints[5] = PCSX.addBreakpoint(midboot_address, 'Exec', 4, '', checked(function()
        -- Entered from the COP0 breakpoint at the shell entry, kernel installed.
        local epc = tonumber(regs.CP0.r[14])
        local a0 = ffi.cast('uint32_t*', ptr(0x200))[0]
        -- Real CPUs only break in kernel mode with DCIC.KD (bit 29); Redux ignores it.
        assert(bit.band(tonumber(regs.CP0.r[7]), 0x20000000) ~= 0, 'DCIC lacks KD')
        assert(cartridge_entered and not midboot_entered)
        assert(epc == 0x80030000, string.format('EPC %08x', epc))
        assert(a0 ~= 0, 'A0 table missing')
        midboot_entered = true
        shell_sp, shell_ra = tonumber(regs.GPR.n.sp), tonumber(regs.GPR.n.ra)
        print(string.format('DEV0_MIDBOOT_ENTERED EPC=%08x A0[0]=%08x SP=%08x RA=%08x SR=%08x', epc, tonumber(a0), tonumber(regs.GPR.n.sp), tonumber(regs.GPR.n.ra), tonumber(regs.CP0.r[12])))
    end))
end
if TEXT_HOOK_ADDRESS ~= 0 then
    devlink_breakpoints[7] = PCSX.addBreakpoint(TEXT_HOOK_ADDRESS, 'Exec', 4, '', checked(function()
        local line = ffi.string(ptr(regs.GPR.n.a0))
        print('SCREEN: ' .. line)
        assert(scenario ~= 'nohost' or not line:find('^FALLBACK:'), 'fell back with an adapter present')
    end))
end
if scenario == 'nohost' then
    local vsyncs = 0
    devlink_vsync = PCSX.Events.createEventListener('GPU::Vsync', function()
        vsyncs = vsyncs + 1
        if vsyncs == 300 then
            print('DEVLINK_NOHOST_WAITING after ' .. vsyncs .. ' vsyncs')
            PCSX.quit(0)
        end
    end)
end
if scenario == 'shell' then
    devlink_breakpoints[6] = PCSX.addBreakpoint(0x80030000, 'Exec', 4, '', checked(function()
        if not midboot_entered then return end
        local r = regs.GPR.n
        assert(tonumber(r.sp) == shell_sp and tonumber(r.ra) == shell_ra,
               string.format('resumed with SP %08x RA %08x', tonumber(r.sp), tonumber(r.ra)))
        assert(bit.band(tonumber(regs.CP0.r[12]), 1) == 0, 'interrupts enabled on resume')
        print(string.format('DEV0_SHELL_RESUMED SP=%08x RA=%08x', tonumber(r.sp), tonumber(r.ra)))
        PCSX.quit(0)
    end))
end
-- dl_ps1_sio0_exchange(context, slot, reload, tx, tx_length, rx) -> length
devlink_breakpoints[1] = PCSX.addBreakpoint(EXCHANGE_ADDRESS, 'Exec', 4, '', checked(function()
    local r = regs.GPR.n
    local args = ffi.cast('uint32_t*', ptr(r.sp + 16))
    local tx_length, rx = tonumber(args[0]), args[1]
    assert(tx_length >= 21 and tx_length <= 256, 'tx length ' .. tx_length)
    if r.a1 ~= adapter_slot then
        assert(session == 0)
        empty_slot_seen = true
        -- Exercise the real SIO0 timeout path on the port without the adapter.
        return
    end
    baud = tonumber(r.a2)
    if baud < fastest then
        r.v0 = 0
        regs.pc = r.ra
        return
    end
    local output = next_frame()
    read_frame(ffi.string(ptr(r.a3), tx_length))
    local length = math.max(#output, tx_length)
    ffi.copy(ptr(rx), output .. string.rep('\0', length - #output), length)
    r.v0 = length
    regs.pc = r.ra
end))

devlink_breakpoints[2] = PCSX.addBreakpoint(SMOKE_ENTRY, 'Exec', 4, '', checked(function()
    local r = regs.GPR.n
    assert(scenario ~= 'shell', 'BOOT.EXE started in the shell scenario')
    if scenario == 'bootexe' then
        assert(midboot_entered and r.t9 == SMOKE_ENTRY and r.a0 == 0)
        print('DEVLINK_BOOTEXE_ENTERED')
        return
    end
    assert(acked == #messages and not waiting and responses == expected_responses)
    assert(adapter_slot == 1 or empty_slot_seen)
    assert(baud == fastest)
    assert(not test_cartridge or cartridge_entered)
    assert(midboot_address == 0 or midboot_entered)
    assert(r.gp == 0 and r.sp == SMOKE_STACK and r.s8 == r.sp)
    assert(r.t9 == SMOKE_ENTRY and r.a0 == 1 and r.ra >= 0x801e0000 and r.ra < 0x80200000)
    assert(r.a1 >= 0x801e0000 and r.a1 < 0x80200000)
    local argv = ffi.cast('uint32_t*', ptr(r.a1))
    assert(argv[1] == 0 and ffi.string(ptr(argv[0])) == 'smoke')
end))

devlink_breakpoints[3] = PCSX.addBreakpoint(DISPLAY_SMOKE_ADDRESS, 'Exec', 4, '', checked(function()
    local marker = ffi.cast('uint32_t*', ptr(MARKER_ADDRESS))[0]
    assert(marker == (scenario == 'bootexe' and 0xd11e0001 or 0xd11ecafe))
    print('DEVLINK_SMOKE_EXECUTED')
    PCSX.quit(0)
end))
