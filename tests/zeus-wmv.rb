# Host check for Zeus Video Player. Optional argument: Didnapper 1.8.3's
# extracted Data/Scripts.rxdata, to check the actual Main without game assets.
module Graphics
  def self.transition(*) = nil
  def self.update = nil
  def self.freeze = nil
end
class Win32API
  def initialize(*) = nil
  def call(*) = 0
end
require_relative '../launcher/legacy_ruby_compat'
require_relative '../launcher/rgss_extensions'

main = <<~'MAIN'.gsub("\n", "\r\n")
  if RUBY_PLATFORM.include? "mswin"
    Graphics.play_movie( "Movies/IntroR.wmv" )
  end
MAIN
$RGSS_SCRIPTS = [[1, 'Main', '', main]]
module Graphics
  def self.play_movie(filename, *options) = [:original, filename, *options]
end
HardRPGCompat.run
raise 'unrelated script changed' unless $RGSS_SCRIPTS.last[3].equal?(main)

module Graphics
  ZVP_OldAviMode = false
end
$imported = { Zeus_Video_Player: __FILE__ }
HardRPGCompat.run
raise 'no native backend' unless $RGSS_SCRIPTS.last[3].equal?(main)

PLAYED = []
def Graphics.__hardrpg_play_wmv(*args) = PLAYED << args
$imported[:Zeus_Video_Player] = 'Other'
HardRPGCompat.run
raise 'other player changed' unless Graphics.play_movie('other.wmv') == [:original, 'other.wmv']
$imported[:Zeus_Video_Player] = __FILE__
HardRPGCompat.run
HardRPGCompat.run
fixed = $RGSS_SCRIPTS.last[3]
raise 'changed unrelated lines' unless fixed == main.sub('RUBY_PLATFORM.include? "mswin"', 'true')
eval(fixed)
raise 'guarded movie' unless PLAYED.shift == ['Movies/IntroR.wmv', 100, true]
Graphics.play_movie('Movies/custom.WMV', false, false)
raise 'unguarded movie or cancellable flag' unless PLAYED.shift == ['Movies/custom.WMV', 100, false]
raise 'other format changed' unless Graphics.play_movie('Intro.avi', false) == [:original, 'Intro.avi', false]
raise 'played twice' unless PLAYED.empty?
[
  main.sub('mswin', 'linux'), main.sub('wmv', 'avi'), main.sub('Graphics', 'Other'),
  main.sub('end', "  win32_only\nend"), main.sub('end', "else\n  fallback\nend"),
  main.sub('"Movies/IntroR.wmv"', 'variable'), main.sub(' )', ', win32_only() )'),
  "<<~TEXT\n#{main}TEXT\n", "=begin\n#{main}=end\n", "bad(\n#{main}"
].each { |source| raise "unexpected rewrite: #{source}" if HardRPGZeusWMV.open_guard(source) }

if ARGV[0]
  require 'zlib'
  $RGSS_SCRIPTS = Marshal.load(File.binread(ARGV[0]))
  [91, 105, 145].each do |i|
    section = $RGSS_SCRIPTS.fetch(i)
    section[3] = Zlib::Inflate.inflate(section[2]).force_encoding('UTF-8')
  end
  Graphics.send(:remove_const, :ZVP_OldAviMode)
  class Scene_Title
    def main = ($scene = nil)
  end
  [91, 105, 145].each do |i|
    eval($RGSS_SCRIPTS[i][3], TOPLEVEL_BINDING, "Section#{i}")
    HardRPGCompat.run
  end
  raise 'real intro' unless PLAYED == [['Movies/IntroR.wmv', 100, true]]
  Graphics.play_movie('Movies/IntroR.wmv', false)
  raise 'real unguarded intro' unless PLAYED.last == ['Movies/IntroR.wmv', 100, false]
  puts 'Didnapper Zeus, F12 and Main: ok'
end
puts 'zeus-wmv: ok'
