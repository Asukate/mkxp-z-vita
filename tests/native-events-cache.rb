# launcher/native_events.rb keeps what it read from each script section, and a second start reads
# that instead of the scripts. The kept methods must be the ones a fresh read finds.
module Kernel; private def rgss_main; yield if block_given?; end; end
module HardRPGNative; end
module Graphics; def self.update(*); end; end
require_relative '../launcher/native_events'

def check(label, ok)
  raise "#{label} failed" unless ok
end

C = HardRPGNative::SectionCache
SECTION = <<~RUBY
  class Game_Event < Game_Character
    def near_the_screen?(dx = 12, dy = 8)
      ax = $game_map.adjust_x(@real_x) - Graphics.width / 2 / 32
      ay = $game_map.adjust_y(@real_y) - Graphics.height / 2 / 32
      ax >= -dx && ax <= dx && ay >= -dy && ay <= dy  # in range
    end
  end
  class Window_Other
    def refresh
      draw_text(0, 0, 10, 10, "#")
    end
  end
RUBY
require 'tmpdir'
dir = Dir.mktmpdir('native-events-cache-')
begin
  $hardrpg_native_events_cache = File.join(dir, 'cache', 'native-events.dat')
  fresh = HardRPGNative::Norm.methods(SECTION).select { |k, _| k.start_with?('Game_Event#') }.to_a
  check('first read', C.methods(SECTION) == fresh && fresh.size == 1)
  rgss_main { }
  check('kept at rgss_main', File.file?($hardrpg_native_events_cache))
  C.instance_variable_set(:@sections, nil)
  calls = 0
  HardRPGNative::Norm.singleton_class.send(:alias_method, :plain_methods, :methods)
  HardRPGNative::Norm.define_singleton_method(:methods) { |s| calls += 1; plain_methods(s) }
  check('second start reads the kept methods', C.methods(SECTION) == fresh && calls == 0)
  check('a changed section is read again', C.methods(SECTION + "\n") == fresh && calls == 1)
  # A section the block rejects (it opens none of the checked classes) is kept as such: the next
  # start neither searches it nor reads it.
  OTHER = "class Window_Only\n  def refresh; end\nend\n"
  asked = 0
  check('rejected section', C.methods(OTHER) { asked += 1; false }.nil? && asked == 1 && calls == 1)
  rgss_main { }
  C.instance_variable_set(:@sections, nil)
  check('rejected section is not searched again', C.methods(OTHER) { asked += 1; false }.nil? && asked == 1 && calls == 1)
  check('a matching section is read', C.methods(SECTION) { true } == fresh && calls == 1)
  File.binwrite($hardrpg_native_events_cache, 'garbage')
  C.instance_variable_set(:@sections, nil)
  check('a damaged file is ignored', C.methods(SECTION) == fresh && calls == 2)
ensure
  $hardrpg_native_events_cache = nil
  Dir.glob(File.join(dir, '**', '*')).sort.reverse.each { |f| File.directory?(f) ? Dir.rmdir(f) : File.delete(f) }
  Dir.rmdir(dir)
end
# STOCK_METHODS answers exactly what scanning STOCK's keys answered.
N = HardRPGNative
probe = N::STOCK.keys.map { |k| k.sub(/:\d+:\d+:\d+\z/, '') }.uniq
probe += probe.map { |k| k + 'x' } + probe.map { |k| k.sub('#', '#x') } + ['Game_Map#', 'Nope#update']
probe.each do |key|
  check("stock method #{key}", !!N::STOCK_METHODS[key] == N::STOCK.keys.any? { |k| k.start_with?("#{key}:") })
end
puts 'Native events section cache checks passed'
