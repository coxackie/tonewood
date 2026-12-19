-- SPDX-License-Identifier: GPL-3.0-only
-- Keep preferences in their own WirePlumber state, never in player target metadata.
local linking = require ("linking-utils")
local state = StateMetadata ("tonewood-exclusions")
local select_target = EventInterest { Constraint { "event.type", "=", "select-target" } }

-- Remember the policy's choice on this event alone. It already accounts for
-- explicit targets, fallback, media roles and the current desktop default.
SimpleEventHook {
  name = "tonewood/before-filter",
  after = { "linking/find-best-target", "linking/find-audio-group-target" },
  before = "linking/get-filter-from-target",
  interests = { select_target },
  execute = function (event)
    local target = event:get_data ("target")
    if target and target.properties ["node.name"] ~= "tonewood" then
      event:set_data ("tonewood-original", target)
    end
  end
}:register ()

SimpleEventHook {
  name = "tonewood/skip-filter",
  after = "linking/get-filter-from-target",
  before = "linking/prepare-link",
  interests = { select_target },
  execute = function (event)
    local target = event:get_data ("target")
    if not target or target.properties ["node.name"] ~= "tonewood" then return end
    local original = event:get_data ("tonewood-original")
    local sink = target:get_associated_proxy ("node")
    if not original or not sink or sink.properties ["tonewood.exclusions"] ~= "true" then return end
    local stream = event:get_subject ()
    local node = stream:get_associated_proxy ("node")
    if not node then return end
    local p = node.properties
    if p ["media.class"] ~= "Stream/Output/Audio" or p ["node.link-group"] then return end
    -- Same priority and namespaces as the controller. Never use track or node names.
    local key = p ["application.id"] and "id:" .. p ["application.id"]
        or p ["application.process.binary"] and "binary:" .. p ["application.process.binary"]
        or p ["application.name"] and "name:" .. p ["application.name"]
    if not key or not state:get (key) then return end
    local compatible, passthrough = linking.checkPassthroughCompatibility (stream, original)
    if compatible then
      linking:get_flags (stream.id).can_passthrough = passthrough
      event:set_data ("target", original)
    end
  end
}:register ()

SimpleEventHook {
  name = "tonewood/exclusions-changed",
  interests = { EventInterest {
    Constraint { "event.type", "=", "metadata-changed" },
    Constraint { "metadata.name", "=", "tonewood-exclusions" },
  } },
  execute = function (event)
    event:get_source ():call ("schedule-rescan", "linking")
  end
}:register ()

Script.async_activation = true
state:activate (Features.ALL, function (_, err)
  if err then Script:finish_activation_with_error (tostring (err))
  else Script:finish_activation () end
end)
