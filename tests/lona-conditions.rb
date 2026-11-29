# Check HardRPGLonaConditions (launcher/vxace_map_speedups.rb): LonaRPG's palette mod conditions,
# compiled once, give what the mod's own eval gives, and it stays off for any other method text.
require 'tmpdir'
src = File.read(File.expand_path('../launcher/native_events.rb', __dir__), encoding: 'UTF-8')
eval("module HardRPGNative\n#{src[/  module Norm.*?\n  end\n/m]}\nend")
module Graphics; def self.update; end; end
module Kernel; private def rgss_main; end; end
$RGSS_SCRIPTS = []
require_relative '../launcher/vxace_map_speedups'

def check(label, ok)
  raise "#{label} failed" unless ok
end

# The mod's class as it ships (whitespace and tabs as in the file).
MOD = <<~RUBY
  class BitmapChangerSwapSettings
  \tattr_accessor :condition
  \tdef initialize(c)
  \t\t@condition = c
  \tend

  \tdef check_condition
  \t\tbegin
  \t\t\treturn true if condition.nil?
  \t\t\treturn eval(condition)
  \t\trescue
  \t\t\treturn false
  \t\tend
  \tend
  end
RUBY

class FakeActor
  attr_accessor :stat
  def initialize(race, stacks) = (@stat = { 'RaceRecord' => race }; @stacks = stacks)
  def state_stack(id) = @stacks.fetch(id, 0)
end
class FakePlayer; attr_accessor :actor; end
class FakeActors; attr_accessor :length; end

TEXTS = [
  "if $game_actors.length>0 then $game_player.actor.stat['RaceRecord'] ==  'Moot' end",
  "if $game_actors.length>0 then !($game_player.actor.stat['RaceRecord'] == 'TrueDeepone') end",
  "if $game_actors.length>0 then $game_player.actor.state_stack(69) > 0 end",
  "$game_player.actor.state_stack(99) > 0",        # raises when there is no player: false
  "if true then 1 + end",                           # SyntaxError, raised as the mod raises it
  "binding.local_variable_defined?(:x)",           # in place
  "nil", "false", "3",
].freeze

Dir.mktmpdir do |dir|
  path = File.join(dir, 'ModScripts', '2_LonaBitmapChanger.rb')
  Dir.mkdir(File.dirname(path))
  File.write(path, MOD)
  eval(MOD, TOPLEVEL_BINDING, path, 1)
  orig = BitmapChangerSwapSettings.instance_method(:check_condition)

  answer = lambda do |text, m|
    begin
      [:ok, m.bind(BitmapChangerSwapSettings.new(text)).call]
    rescue ScriptError => e
      [:raise, e.class]
    end
  end
  worlds = [
    -> { $game_actors = nil; $game_player = nil },
    -> { $game_actors = FakeActors.new.tap { |a| a.length = 0 }; $game_player = nil },
    -> { $game_actors = FakeActors.new.tap { |a| a.length = 1 }; $game_player = FakePlayer.new.tap { |p| p.actor = FakeActor.new('Moot', 69 => 2) } },
    -> { $game_actors = FakeActors.new.tap { |a| a.length = 1 }; $game_player = FakePlayer.new.tap { |p| p.actor = FakeActor.new('TrueDeepone', {}) } },
  ]
  before = worlds.map { |w| w.call; TEXTS.map { |t| answer.(t, orig) } + [answer.(nil, orig)] }

  HardRPGLonaConditions.install
  check('installs on the mod text', HardRPGLonaConditions.status == 'on')
  now = BitmapChangerSwapSettings.instance_method(:check_condition)
  2.times do
    after = worlds.map { |w| w.call; TEXTS.map { |t| answer.(t, now) } + [answer.(nil, now)] }
    check('same answers as eval', after == before)
  end
  check('compiled once', BitmapChangerSwapSettings.private_instance_methods.grep(/__hardrpg_condition_/).size == 7)
end

# Any other text: stays off.
HardRPGLonaConditions.instance_variable_set(:@status, nil)
Dir.mktmpdir do |dir|
  path = File.join(dir, 'ModScripts', '2_LonaBitmapChanger.rb')
  Dir.mkdir(File.dirname(path))
  other = MOD.sub('return false', 'return nil')
  File.write(path, other)
  Object.send(:remove_const, :BitmapChangerSwapSettings)
  eval(other, TOPLEVEL_BINDING, path, 1)
  HardRPGLonaConditions.install
  check('off for other text', HardRPGLonaConditions.status == 'off (other text)')
end
puts 'LonaRPG filter condition checks passed'
