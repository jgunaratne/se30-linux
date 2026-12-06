-- Runs inside MAME (-autoboot_script) and reports what the boot loader is
-- doing, for machines that are emulated without a screen.
--
-- Twice a second it looks at where the CPU is and at stage 2's header in the
-- guest's memory, and appends a line to $MAME_WATCH_LOG for everything it
-- has not reported before: the emulated time in seconds, then one of
--
--   rom                the Mac's ROM is running
--   loader <mmu>       stage 2 is in memory and was caught running. That
--                      can be a while after it started: as long as it has
--                      the ROM read the disk, the CPU is mostly in the ROM.
--   failed: <message>  stage 2 gave up (boot/layout.h, S2_FAILURE)
--   handover <mmu>     stage 2 has begun to write the kernel's bootinfo
--   kernel             the kernel is unpacked and the CPU has left the loader
--
-- <mmu> is the 68030's address translation as it is at that moment: the
-- registers TC, CRP, TT0 and TT1. Under the ROM that shows what the loader
-- has to undo (there is one line per setting seen: the ROM changes it when
-- it switches between 24-bit and 32-bit mode). At the handover it shows
-- whether the loader did: writing the bootinfo is the last thing stage 2
-- does before it jumps to the kernel, and the first after it has turned
-- translation off.
--
-- test/emulators.py sets the environment; the addresses come from
-- boot/layout.h and from the kernel that was built.

local log_path = os.getenv("MAME_WATCH_LOG")
local stage2 = tonumber(os.getenv("MAME_WATCH_STAGE2"))
local failure = tonumber(os.getenv("MAME_WATCH_FAILURE"))
local kernel = tonumber(os.getenv("MAME_WATCH_KERNEL"))
local bootinfo = tonumber(os.getenv("MAME_WATCH_BOOTINFO"))
local MAGIC = 0x53453330 -- "SE30", the start of stage 2's header
local ROM_BASE = 0x40000000

local cpu = manager.machine.devices[":maincpu"]
local mem = cpu.spaces["program"]
local frames = 0
local reported = {}
local before_kernel = nil -- what was at the kernel's address before it
local kernel_seen = false

local function c_string(addr)
  local chars = {}
  for i = 0, 119 do
    local c = mem:read_u8(addr + i)
    if c == 0 then break end
    chars[#chars + 1] = string.char(c)
  end
  return table.concat(chars)
end

local function report(text)
  if reported[text] then return end
  reported[text] = true
  local f = io.open(log_path, "a")
  f:write(string.format("%.1f %s\n", manager.machine.time:as_double(), text))
  f:close()
end

local function mmu()
  local state = cpu.state
  if not state["TC"] then return "" end -- not a CPU with a 68030's MMU
  return string.format(" tc=%08X crp=%08X:%08X tt0=%08X tt1=%08X",
    state["TC"].value, state["CRP_LIMIT"].value, state["CRP_APTR"].value,
    state["TT0"].value, state["TT1"].value)
end

-- Fires on the first write to the kernel's bootinfo. The handle must stay
-- referenced, or the tap is collected and removed.
local handover_tap = nil
local handed_over = false

local function watch_for_handover()
  if handover_tap or not bootinfo then return end
  handover_tap = mem:install_write_tap(bootinfo, bootinfo + 3, "bootinfo",
    function(offset, data, mask)
      if not handed_over then
        handed_over = true
        report("handover" .. mmu())
      end
    end)
end

local function look()
  -- Once the kernel runs, the loader's memory is the kernel's to reuse.
  if kernel_seen then return end
  local pc = cpu.state["PC"].value
  if mem:read_u32(stage2) ~= MAGIC then
    if pc >= ROM_BASE then report("rom") end
    return
  end
  local message = mem:read_u32(failure)
  if message ~= 0 then
    report("failed: " .. c_string(message))
  elseif pc >= stage2 and pc < ROM_BASE then
    if not before_kernel then before_kernel = mem:read_u32(kernel) end
    watch_for_handover()
    if not handed_over then report("loader" .. mmu()) end
  elseif before_kernel and pc < stage2 and
      mem:read_u32(kernel) ~= before_kernel then
    -- The loader calls the ROM (and whatever the ROM keeps in low memory)
    -- to read the disk, but not after it has unpacked the kernel.
    kernel_seen = true
    report("kernel")
  end
end

-- The subscription must stay referenced, or it is collected and stops.
watch_subscription = emu.add_machine_frame_notifier(function()
  frames = frames + 1
  if frames % 30 == 0 then look() end
end)
