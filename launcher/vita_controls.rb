# Optional touch controls and pointer feedback. Bitmaps are allocated once;
# game input remains owned by the native RGSS input layer.
if Input.respond_to?(:vita_controls) && Input.vita_controls[0]
  module HardRPGControlOverlay
    PROFILE = Input.vita_controls.freeze
    # The pointer: a white arrow with a black outline, tip at (0, 0), the
    # same pixels as the MV/MZ runtime's arrow.
    ARROW = ['B', 'BB', 'BWB', 'BWWB', 'BWWWB', 'BWWWWB', 'BWWWWWB', 'BWWWWWWB',
             'BWWWWWWWB', 'BWWWWWWWWB', 'BWWWWWWWWWB', 'BWWWWWWBBBBB', 'BWWWBWWB',
             'BWWBBWWB', 'BWB  BWWB', 'BB   BWWB', 'B     BWWB', '      BWWB',
             '       BB'].freeze
    def self.box(x, y, w, h, label)
      sprite = Sprite.new
      sprite.bitmap = Bitmap.new(w, h)
      @bitmaps << sprite.bitmap
      sprite.bitmap.fill_rect(0, 0, w, h, Color.new(24, 8, 12, 150))
      sprite.bitmap.fill_rect(0, 0, w, 2, Color.new(255, 210, 210, 200))
      sprite.bitmap.font.size = 14
      sprite.bitmap.draw_text(2, 0, w - 4, h, label, 1)
      sprite.x, sprite.y, sprite.z = x, y, 999_999
      sprite
    end
    def self.update
      profile = PROFILE
      w, h = Graphics.width, Graphics.height
      if @width != w || @height != h || (@sprites && @sprites.any? { |s| s.disposed? })
        (@bitmaps || []).each { |b| b.dispose unless b.disposed? }
        (@sprites || []).each { |s| s.dispose unless s.disposed? }
        @sprites = []
        @bitmaps = []
        @pointer = nil
        @width, @height = w, h
        bw, bh = (w * 0.25).to_i, (h * 0.2).to_i
        if profile[1] == 1
          @sprites << box(0, h - bh, bw, bh, profile[4])
          @sprites << box(w - bw, h - bh, bw, bh, profile[5])
        elsif profile[1] == 3
          dw, dh = (w * 0.36).to_i, (h * 0.45).to_i
          @sprites << box(0, h - dh, dw, dh, 'D-pad')
          @sprites << box(w - bw, h - bh, bw, bh, profile[5])
        end
        if profile[3]
          @pointer = Sprite.new
          @pointer.bitmap = Bitmap.new(12, ARROW.size)
          @bitmaps << @pointer.bitmap
          ink = { 'B' => Color.new(0, 0, 0), 'W' => Color.new(255, 255, 255) }
          ARROW.each_with_index do |row, py|
            row.each_char.with_index do |c, px|
              @pointer.bitmap.fill_rect(px, py, 1, 1, ink[c]) if ink[c]
            end
          end
          @pointer.z = 1_000_000
          @sprites << @pointer
        end
      end
      if @pointer
        x = [[Input.mouse_x, 0].max, w - 1].min
        y = [[Input.mouse_y, 0].max, h - 1].min
        # Shown while it moves or a mouse button is held, then 2 s later it
        # fades out over half a second until the next move or click.
        # Some games replace Input.press? with their own mouse script.
        held = defined?(Input::MOUSELEFT) &&
               ((Input.press?(Input::MOUSELEFT) || Input.press?(Input::MOUSERIGHT)) rescue false)
        if x != @pointer.x || y != @pointer.y || held || !@pointer_moved
          @pointer_moved = Graphics.frame_count
        end
        @pointer.x, @pointer.y = x, y
        idle = Graphics.frame_count - @pointer_moved
        @pointer.opacity = idle <= 120 ? 255 : [255 - (idle - 120) * 255 / 30, 0].max
      end
    end
  end
  class << Graphics
    alias hardrpg_controls_update update
    def update
      HardRPGControlOverlay.update
      hardrpg_controls_update
    end
  end
end
