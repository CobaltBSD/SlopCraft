-- tests/run.sh screentest, the Lua half of java/testmods/screentest: Forge has one event bus, so a Lua mod's ticket's
-- ForceChunkEvent / UnforceChunkEvent reach the Forge mod's handlers and the Forge mod's ticket's reach these. Every
-- ticket event is logged ("screenlua: force <mod> <x> <z>"); at the server's tick 50 this mod forces chunk (30, 30)
-- with a ticket of its own and at tick 70 lets it go (the Forge mod's are (20, 20) at 40 and 60).
local ticks, ticket = 0, nil

sc.chunks.set_callback(function(tickets, dim) end)

sc.on('force_chunk', function(e)
    sc.log('screenlua: force ' .. e.ticket.mod .. ' ' .. e.chunk_x .. ' ' .. e.chunk_z)
end)

sc.on('unforce_chunk', function(e)
    sc.log('screenlua: unforce ' .. e.ticket.mod .. ' ' .. e.chunk_x .. ' ' .. e.chunk_z)
end)

sc.on('server_tick', function(e)
    if e.phase ~= 'end' then return end
    ticks = ticks + 1
    if ticks == 50 then
        ticket = sc.chunks.request_ticket(0)
        if ticket then ticket:force(30, 30) else sc.log('screenlua: no ticket') end
    elseif ticks == 70 and ticket then
        ticket:unforce(30, 30)
    end
end)
