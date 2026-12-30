local minnow = require("minnow")
local ui = require("minnow.ui")
local process = require("minnow.process")
local notifications = require("minnow.notifications")

local look = {
  position = "top_right", margin = 12, width = 380, gap = 8,
  most = 5, -- popups at once, the others wait until there is room
  background = "#1e1e2ef0", color = "#cdd6f4", link = "#89b4fa",
  border = { low = "#45475a", normal = "#89b4fa", critical = "#f38ba8" },
  padding = 12, radius = 12, icon_size = 40,
  title_size = 14, text_size = 13, small_size = 11, body_lines = 6,
  time = "%H:%M", close = "×",
}

-- Seconds, if a program does not ask for a time of its own.
notifications.timeout = 6
notifications.popup_limit = look.most
notifications.resume_timeout = 1 -- at least this long after the pointer has left
-- Programs ask what they can use, so only say this if your popups have it.
notifications.shows_links = true
notifications.takes_replies = true

local small_button = {
  grow = 1, padding = { x = 10, y = 6 }, radius = 6, justify = "center",
  background = "#ffffff18", hover = { background = "#ffffff30" },
}

local function open_link(link)
  process.launch { command = { "xdg-open", link } }
end

local function header(n)
  return ui.row {
    gap = 10, align = "start",
    ui.icon {
      visible = function() return n.image ~= "" or n.icon ~= "" end,
      name = function() return n.image ~= "" and n.image or n.icon end,
      size = look.icon_size, shrink = 0,
    },
    ui.column {
      gap = 2, grow = 1, shrink = 1, size = look.text_size,
      ui.text {
        function() return n.app_name .. "  " .. os.date(look.time, n.time) end,
        size = look.small_size, opacity = 0.6,
      },
      ui.text { function() return n.title end, size = look.title_size, weight = 700, wrap = true, max_lines = 2 },
      ui.text {
        visible = function() return n.body ~= "" end,
        function() return n.body_parts end, -- with bold words and links
        wrap = true, max_lines = look.body_lines,
        link_style = { color = look.link, underline = true }, on_link = open_link,
      },
    },
    ui.button { look.close, shrink = 0, padding = { x = 6 }, on_click = function() n:dismiss() end },
  }
end

local function links(n)
  return ui.each {
    -- The address itself, because the text of a link may promise something else.
    items = function() return n.links end,
    function(link)
      return ui.button {
        link, color = look.link,
        on_click = function() open_link(link) end,
      }
    end,
  }
end

local function buttons(n)
  return ui.row {
    visible = function() return #n.actions > 0 end,
    gap = look.gap,
    ui.each {
      items = function() return { table.unpack(n.actions, 1, 3) } end,
      key = "id",
      function(action)
        return ui.button {
          style = small_button,
          on_click = function() n:invoke(action.id) end,
          action.icon ~= "" and ui.icon { name = action.icon } or ui.text { action.label },
        }
      end,
    },
  }
end

local function card(n)
  local typing = false
  return ui.button {
    -- A click does what the program wants, usually to open its window.
    on_click = function() n:activate() end,
    on_middle_click = function() n:dismiss() end,
    on_enter = function() n.paused = true end,
    on_leave = function() n.paused = typing end,
    padding = look.padding, radius = look.radius, background = look.background,
    border_width = 1, border_color = function() return look.border[n.urgency] end,
    ui.column {
      gap = look.gap, grow = 1,
      header(n),
      ui.progress {
        visible = function() return n.percent ~= nil end,
        value = function() return n.percent or 0 end,
      },
      links(n),
      buttons(n),
      ui.entry {
        visible = function() return n.can_reply end,
        placeholder = function() return n.reply_placeholder end,
        padding = 8, radius = 6, background = "#ffffff18",
        -- It also stays while you type.
        on_focus = function() typing = true; n.paused = true end,
        on_blur = function() typing = false; n.paused = false end,
        on_submit = function(text) n:reply(text) end,
      },
    },
  }
end

local popups = ui.panel {
  id = "notifications", layer = "overlay", keyboard = "on_click",
  position = look.position, margin = look.margin, width = look.width, color = look.color,
  content = function()
    return ui.column {
      gap = look.gap,
      ui.each {
        items = function() return notifications.popups end,
        key = "id",
        card,
      },
    }
  end,
}

-- The panel exists only while there is something to show.
minnow.watch(function()
  if #notifications.popups > 0 then popups:open() else popups:close() end
end)

minnow.command("quiet", function()
  notifications.do_not_disturb = not notifications.do_not_disturb
end)
