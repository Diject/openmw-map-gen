local world = require("openmw.world")
local util = require("openmw.util")
local async = require("openmw.async")
local core = require("openmw.core")

local started = false
local finished = false
local freeFrameCounter = 0

local cells = {}
for i, c in ipairs(world.cells) do
	table.insert(cells, c)
end
local cellCount = #cells
local currentIndex = cellCount + 1

local cellFrameCounter = freeFrameCounter
local timeFromLast
local lastTimestamp
local tm = core.getRealTime()

print("Number of cells: ", cellCount)

local step = 0

local advWMapPath = world.getExtractorMainOptions().advWMapDir
local clearOutputDirs = world.getExtractorMainOptions().clearOutputDirs


local uiTimerActive = false
local function startUITimer()
    if uiTimerActive then return end

    local function func()
        if finished then return end

        local timeLeftStr
        if timeFromLast then
            local estimatedTimeLeft = math.max(timeFromLast, 1) / 400 * (currentIndex)
            local minutes = math.floor(estimatedTimeLeft / 60)
            local seconds = estimatedTimeLeft % 60
            timeLeftStr = string.format("%d:%02.0f", minutes, seconds)
        else
            timeLeftStr = "calculating..."
        end
        world.players[1]:sendEvent("builtin:map_extractor:updateMenu", {
            line2 = string.format("Processed %d / %d cells", cellCount - currentIndex + 1, cellCount),
            line3 = string.format("Estimated time left: %s", timeLeftStr),
        })

        async:newUnsavableRealTimeTimer(0.25, func)
    end

    async:newUnsavableRealTimeTimer(0.25, func)
end


local function showTilemapWarning()
    world.players[1]:sendEvent("builtin:map_extractor:updateMenu", {
        line1 = "Generating tile world map...",
        line2 = "The game may freeze for a while.",
        line3 = "",
    })
end


local function showDoneMessage()
    world.players[1]:sendEvent("builtin:map_extractor:updateMenu", {
        line1 = "Map extraction complete.",
        line2 = "",
        line3 = "",
    })
end


local function nextCell()
    if finished then return end

    local cell
    for i = currentIndex - 1, 1, -1 do
        cell = cells[i]
        if cell then
            currentIndex = i
            break
        end
    end

	if not cell then
        finished = true;
        showTilemapWarning()
        async:newUnsavableRealTimeTimer(0.1, function ()
            world.buildTilemap()
        end)
		return false
	end

    cellFrameCounter = freeFrameCounter

    if currentIndex % 400 == 0 then
        local currentTime = core.getRealTime()
        if lastTimestamp then
            if not timeFromLast then
                timeFromLast = currentTime - lastTimestamp
            else
                timeFromLast = (timeFromLast + currentTime - lastTimestamp) / 2
            end
        end
        lastTimestamp = currentTime
    end

	print("Index: ", currentIndex)

	local pos
	if cell.isExterior then
		pos = util.vector3(cell.gridX * 8192 + 4096, cell.gridY * 8192 + 4096, 0)
	else
		pos = util.vector3(0, 0, 0)
	end

	world.players[1]:teleport(cell, pos)

	return true
end


local function doStep()
    if not world.players[1] then return false end

    if step == 0 and advWMapPath then
        step = 1
        world.players[1]:sendEvent("builtin:map_extractor:updateMenu", {
            line1 = "Found \"Advanced World Map\" mod. Would you like to extract map images to its directory?",
            line2 = "", line3 = "",
            btnVisibility = true,
        })

    elseif step <= 1 and clearOutputDirs then
        step = 2
        world.players[1]:sendEvent("builtin:map_extractor:updateMenu", {
            line1 = "Do you want to clear output directories? (Recommended)",
            line2 = "", line3 = "",
            btnVisibility = true,
        })
    else
        step = 999
        tm = core.getRealTime()
        world.players[1]:sendEvent("builtin:map_extractor:updateMenu", {line1 = "Generating world map...", btnVisibility = false})
        async:newUnsavableRealTimeTimer(0.1, function ()
            world.startMapExtraction()
            cellFrameCounter = freeFrameCounter - 100
            started = true
        end)
    end

    return true
end


return {
	engineHandlers = {
        onFreeFrame = function ()
            freeFrameCounter = freeFrameCounter + 1

            if started then

                -- watchdog
                if not finished and freeFrameCounter - cellFrameCounter > 20 then
                    doStep()
                end

                return
            end

            if step == 0 then
                doStep()
            end
        end,
		onMapExtracted = function(c)
			nextCell()
		end,
		onWorldMapExtracted = function ()
			print("World map extracted")
            world.players[1]:sendEvent("builtin:map_extractor:updateMenu", { line1 = "Generating local maps...", btnVisibility = false})
            startUITimer()
            nextCell()
		end,
        onTileMapExtracted = function ()
            print("Finished :", core.getRealTime() - tm)
            showDoneMessage()
        end
	},

    eventHandlers = {
        ["builtin:map_extractor:yesBtn"] = function ()
            if step == 1 then
                world.initAdvWMapPath()
                doStep()
            elseif step == 2 then
                if clearOutputDirs then
                    clearOutputDirs.set(true);
                end
                doStep()
            end
        end,

        ["builtin:map_extractor:noBtn"] = function ()
            if step == 1 then
                doStep()
            elseif step == 2 then
                if clearOutputDirs then
                    clearOutputDirs.set(false);
                end
                doStep()
            end
        end,
    }
}