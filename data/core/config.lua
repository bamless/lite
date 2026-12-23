local config = {}

config.watch_batch_interval = 0.05
config.watch_poll_interval = 5
config.fps = system.get_refresh_rate() or 60
config.blink_timeout = 10
config.max_log_items = 80
config.message_timeout = 3
config.scale = 1
config.mouse_wheel_scroll = 50
config.scroll_duration = 0.1 -- seconds a scroll takes to reach its target
config.file_size_limit = 10
config.ignore_files = "^%."
config.symbol_pattern = "[%a_][%w_]*"
config.non_word_chars = " \t\n/\\()\"':,.;<>~!@#$%^&*|+=[]{}`?-"
config.undo_merge_timeout = 0.3
config.tooltip_delay = 0.5
config.tooltip_fade_time = 0.25
config.max_undos = 10000
config.highlight_current_line = true
config.line_height = 1.2
config.indent_size = 4
config.tab_type = "soft"
config.line_limit = 80

return config
