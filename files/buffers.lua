-- How many pictures the hardware decoder gets memory for (part of jh7110-smooth-video-ubuntu).
--
-- The decoder keeps the pictures it still needs, and mpv holds up to 4 more. With too few the
-- video stands still: ffmpeg's usual 20 aren't enough for videos with 16 reference pictures. 4K
-- pictures are big, though, and all video memory together is 512 MiB, so there it's just enough.
mp.add_hook("on_preloaded", 50, function()
    local size = 0
    for _, t in ipairs(mp.get_property_native("track-list") or {}) do
        if t.type == "video" and not t.albumart and (t.codec == "h264" or t.codec == "hevc") then
            size = math.max(size, (t["demux-w"] or 0) * (t["demux-h"] or 0))
        end
    end
    if size > 0 then
        mp.set_property("file-local-options/vd-lavc-o",
            size > 1920 * 1088 and "num_capture_buffers=14,num_output_buffers=4" or "num_capture_buffers=28")
    end
end)
