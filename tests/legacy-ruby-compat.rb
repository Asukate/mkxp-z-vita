# Check launcher/legacy_ruby_compat.rb against the parser it runs behind.
# Each case is shipped-game syntax that Ruby 1.8/1.9 accepted; the test
# raises the real SyntaxError, repairs with the real message, the way the
# engine does, and checks what the repaired section computes.
require_relative '../launcher/legacy_ruby_compat'

# WF-RGSS version probes (Shin Megami Tensei VX). This host has no rgss_main
# and no RPG::Cache, so it answers as a VX game would.
module Kernel
  private
  def rpgvx?
    defined? Graphics.resize_screen
  end
  def rpgvxace?
    defined? BasicObject
  end
  def wfrgss_other_probe?
    :untouched
  end
end
raise 'rpgvxace? not answered from the engine' unless rpgvxace? == false
raise 'rpgvx? not answered from the engine' unless rpgvx? == true
raise 'probe visibility changed' unless Kernel.private_method_defined?(:rpgvxace?)
raise 'other Kernel methods touched' unless wfrgss_other_probe? == :untouched

# Peephole guard: only WF-RGSS games compile without it.
raise 'peephole turned off without WF-RGSS' if RubyVM::InstructionSequence.compile_option[:peephole_optimization] == false
raise 'WF-RGSS section not recognised' unless HardRPGCompileGuard.wf_rgss?([[1, 'WF-RGSS Scripts Base rev-29', '', '']])
raise 'WF-RGSS text not recognised' unless HardRPGCompileGuard.wf_rgss?([[1, 'Base', '', '# WF-RGSS base']])
raise 'other game taken for WF-RGSS' if HardRPGCompileGuard.wf_rgss?([[1, 'Main', '', 'rgss_main { }']]) || HardRPGCompileGuard.wf_rgss?(nil)

# Saba 3D Dungeon redraws: held until the frame is shown, deduplicated.
raise 'dungeon script not recognised' unless HardRPGDungeonRedraw.uses_script?([[1, '3D', '', "class Dungeon_Sprite\n  def refresh_3d\n"]])
raise 'other game taken for the dungeon script' if HardRPGDungeonRedraw.uses_script?([[1, 'Main', '', 'rgss_main { }']])
TestPage = Object.new
class TestEvent
  attr_accessor :id, :x, :y, :direction, :through, :transparent, :tile_id, :character_name, :character_index
  def initialize(x, y)
    @id = 1; @x = x; @y = y; @direction = 2; @through = false; @transparent = false
    @tile_id = 0; @character_name = 'door'; @character_index = 0; @page = TestPage
  end
end
class TestMap
  attr_reader :events, :data, :map_id
  def initialize; @events = { 1 => TestEvent.new(3, 3) }; @data = []; @map_id = 7; @animation_type = 0; end
end
class Game_Player
  attr_reader :x, :y, :direction
  def initialize; @x = 1; @y = 1; @direction = 8; @move_front = false; @rotation_left = false; @rotation_right = false; end
  def move_front?; @move_front; end
  def rotation_left?; @rotation_left; end
  def rotation_right?; @rotation_right; end
end
class TestBitmap; def disposed?; false; end; end
class Dungeon_Sprite
  attr_reader :draws
  def initialize; @sprites = []; @bitmaps = [TestBitmap.new]; @dark = Object.new; @character_sprites = []; @draws = []; end
  def refresh_3d; @draws << [$game_player.x, $game_player.move_front?, $game_map.instance_variable_get(:@animation_type)]; end
end
$game_player = Game_Player.new
$game_map = TestMap.new
$game_switches = []
raise 'dungeon patch not installed' unless HardRPGDungeonRedraw.install
view = Dungeon_Sprite.new
view.refresh_3d
raise 'drawn before the frame was shown' unless view.draws.empty?
HardRPGDungeonRedraw.flush
raise 'first view not drawn' unless view.draws == [[1, false, 0]]
# Held into a wall: half-step view, then the same view as before, each frame.
3.times do
  $game_player.instance_variable_set(:@move_front, true); $game_map.instance_variable_set(:@animation_type, 2)
  view.refresh_3d
  $game_player.instance_variable_set(:@move_front, false)
  view.refresh_3d
  HardRPGDungeonRedraw.flush
end
raise "wall bump frames redrew: #{view.draws.inspect}" unless view.draws == [[1, false, 0]]
# A real step: half-step view requested, then the move lands in the same frame.
$game_player.instance_variable_set(:@move_front, true)
view.refresh_3d
$game_player.instance_variable_set(:@x, 2)
HardRPGDungeonRedraw.flush
raise "half step not drawn where it was asked: #{view.draws.inspect}" unless view.draws.last == [1, true, 2]
raise 'player not restored after the late draw' unless $game_player.x == 2 && $game_player.move_front?
# A door opening (event page change) must redraw the same position.
$game_player.instance_variable_set(:@move_front, false); $game_map.instance_variable_set(:@animation_type, 0)
view.refresh_3d; HardRPGDungeonRedraw.flush
count = view.draws.size
$game_map.events[1].instance_variable_set(:@page, Object.new)
view.refresh_3d; HardRPGDungeonRedraw.flush
raise 'event change did not redraw' unless view.draws.size == count + 1
view.refresh_3d; HardRPGDungeonRedraw.flush
raise 'unchanged view redrawn' unless view.draws.size == count + 1

# Between turns only the middle half of each layer is drawn; ops are cut to it.
class Rect
  attr_accessor :x, :y, :width, :height
  def initialize(x, y, w, h); @x = x; @y = y; @width = w; @height = h; end
end
class Bitmap
  attr_reader :log, :width, :height
  def initialize(w, h); @width = w; @height = h; @log = []; end
  def disposed?; false; end
  def blt(x, y, _src, rect, _opacity = 255); @log << [:blt, x, y, rect.x, rect.width]; self; end
  def stretch_blt(d, _src, _s, _opacity = 255); @log << [:stretch, d.x, d.width]; self; end
  def fill_rect(*a); @log << [:fill, *a]; self; end
  def clear_rect(*a); @log << [:clear, *a.map { |v| v.is_a?(Rect) ? [v.x, v.width] : v }]; self; end
end
layer = Bitmap.new(1064, 416).extend(HardRPGDungeonClip)
layer.instance_variable_set(:@hardrpg_clip, [266, 798])
wall = Bitmap.new(200, 336)
layer.blt(200.7, 10, wall, Rect.new(0, 0, 200, 336))  # left part hidden
layer.blt(900, 0, wall, Rect.new(0, 0, 100, 10))      # wholly hidden
layer.blt(300, 0, wall, Rect.new(0, 0, 100, 10))      # wholly shown
layer.blt(200, 0, wall, Rect.new(150, 0, 100, 10))    # source rect overhangs: as written
layer.stretch_blt(Rect.new(0, 0, 1064, 416), Bitmap.new(1, 1), Rect.new(0, 0, 1, 1))
layer.stretch_blt(Rect.new(0, 0, 1064, 416), wall, Rect.new(0, 0, 200, 336))  # scaled image: as written
layer.fill_rect(0, 5, 1064, 10, :colour)
layer.clear_rect(Rect.new(0, 0, 1064, 416))
layer.instance_variable_set(:@hardrpg_clip, nil)
layer.clear_rect(0, 0, 1064, 416)
want = [[:blt, 266, 10, 66, 134], [:blt, 300, 0, 0, 100], [:blt, 200, 0, 150, 100],
        [:stretch, 266, 532], [:stretch, 0, 1064], [:fill, 266, 5, 532, 10, :colour],
        [:clear, 266, 0, 532, 416], [:clear, 0, 0, 1064, 416]]
raise "clipped ops wrong: #{layer.log.inspect}" unless layer.log == want

class TestSprite
  attr_accessor :bitmap, :src_rect, :visible
  def initialize(bitmap); @bitmap = bitmap; @src_rect = Rect.new(266, 0, 532, 416); @visible = true; end
  def disposed?; false; end
end
class WideView < Dungeon_Sprite
  attr_reader :clips
  def initialize
    super
    @bitmaps = Array.new(4) { Bitmap.new(1064, 416) }
    @sprites = @bitmaps.map { |b| TestSprite.new(b) }
    @start_ox = 266
    @clips = []
  end
  def sprites; @sprites; end
  def __hardrpg_refresh_3d; @clips << @bitmaps.map { |b| b.instance_variable_get(:@hardrpg_clip) }.uniq; end
end
$game_player.instance_variable_set(:@x, 5)
wide = WideView.new
wide.refresh_3d; HardRPGDungeonRedraw.flush
raise "step view not clipped: #{wide.clips.inspect}" unless wide.clips == [[[266, 798]]]
raise 'clip left set after the draw' unless wide.instance_variable_get(:@bitmaps).all? { |b| b.instance_variable_get(:@hardrpg_clip).nil? }
HardRPGDungeonRedraw.flush
raise 'redrawn with nothing changed' unless wide.clips.size == 1
# A sprite shows other columns without a new draw: the view is drawn in full.
wide.sprites[2].src_rect.x = 300
HardRPGDungeonRedraw.flush
raise "hidden columns not drawn when shown: #{wide.clips.inspect}" unless wide.clips.last == [nil] && wide.clips.size == 2
HardRPGDungeonRedraw.flush
raise 'full view drawn twice' unless wide.clips.size == 2
# Turning: the whole width is drawn.
wide.sprites[2].src_rect.x = 266
$game_player.instance_variable_set(:@rotation_right, true)
wide.refresh_3d; HardRPGDungeonRedraw.flush
raise "turn view clipped: #{wide.clips.inspect}" unless wide.clips.last == [nil]
$game_player.instance_variable_set(:@rotation_right, false)
HardRPGDungeonRedraw.clip = false
$game_player.instance_variable_set(:@x, 6)
wide.refresh_3d; HardRPGDungeonRedraw.flush
raise 'clip not switched off' unless wide.clips.last == [nil]
HardRPGDungeonRedraw.clip = true

# KGC Passive Skills: the actor copy is skipped only when nothing reads it.
kgc = "def restore_passive_rev\n  dummy = Marshal.load(Marshal.dump(self)) unless @passive_dummy_flag\nend\nattr_accessor :passive_dummy_flag\n"
raise 'passive script not recognised' unless HardRPGPassiveSkillFast.uses_script?([[1, 'KGC', '', kgc]])
raise 'other game taken for the passive script' if HardRPGPassiveSkillFast.uses_script?([[1, 'Main', '', 'rgss_main { }']])
module RPG
  class Skill
    attr_reader :passive, :passive_conditions, :passive_effects
    def initialize(passive, conditions = {}, effects = {})
      @passive, @passive_conditions, @passive_effects = passive, conditions, effects
    end
  end
end
$passive_copies = 0
class Game_Actor
  attr_accessor :passive_dummy_flag, :skills, :weapons, :bonus
  def initialize(skills, weapons = []); @skills = skills; @weapons = weapons; end
  def restore_passive_rev
    unless @passive_dummy_flag
      dummy = Marshal.load(Marshal.dump(self))
      $passive_copies += 1
      dummy.passive_dummy_flag = true
      dummy.restore_passive_rev
    end
    @bonus = @skills.count { |s| passive_skill_valid?(s, dummy) }
  end
  def passive_skill_valid?(skill, dummy)
    return false unless skill.passive
    return true if @passive_dummy_flag
    skill.passive_conditions.each { |_k, v| next if v.empty?; return false if (v & dummy.weapons).empty? }
    true
  end
end
raise 'passive patch not installed' unless HardRPGPassiveSkillFast.install
check_passive = lambda { |label, ok| raise label unless ok }
plain = Game_Actor.new([RPG::Skill.new(true), RPG::Skill.new(false), RPG::Skill.new(true, weapon: [])])
plain.restore_passive_rev
check_passive.('copy made without conditions', $passive_copies == 0)
check_passive.('bonus without conditions', plain.bonus == 2)
check_passive.('dummy flag left behind', !plain.instance_variable_defined?(:@passive_dummy_flag))
armed = Game_Actor.new([RPG::Skill.new(true, weapon: [5])], [5])
armed.restore_passive_rev
check_passive.('copy skipped with a condition', $passive_copies == 1 && armed.bonus == 1)
unarmed = Game_Actor.new([RPG::Skill.new(true, weapon: [5])], [3])
unarmed.restore_passive_rev
check_passive.('condition ignored', $passive_copies == 2 && unarmed.bonus == 0)
dual = Game_Actor.new([RPG::Skill.new(true, {}, two_swords_style: true)])
dual.restore_passive_rev
check_passive.('copy skipped for two-weapon skill', $passive_copies == 3 && dual.bonus == 1)

# WF-RGSS Thread.critical blocks.
saved = Thread.critical
Thread.critical = true
raise 'Thread.critical not kept' unless Thread.critical == true
Thread.critical = saved
raise 'Thread.critical not restored' unless Thread.critical == false

# Ruby 1.8 Object#id (Finding Paradise's caterpillar reads nil.id).
raise 'nil.id wrong' unless nil.id == 4 && true.id == 2 && false.id == 0
raise 'Object#id wrong' unless (o = Object.new).id == o.object_id
raise 'own id changed' unless Struct.new(:id).new(7).id == 7

# Ruby 1.8 Object#to_a (Shin Megami Tensei VX state ids).
raise 'Integer#to_a missing' unless 77.to_a == [77] && 77.to_a[0] == 77
raise 'Range#to_a changed' unless (1..3).to_a == [1, 2, 3]
raise 'nil.to_a changed' unless nil.to_a == []
raise 'Hash#to_a changed' unless({1 => 2}.to_a == [[1, 2]])

# Ruby 1.8 Object#id (Exit Fate's party screen reads nil.id, issue 15).
raise 'nil.id not the Ruby 1.8 value' unless nil.id == 4
raise 'true.id not the Ruby 1.8 value' unless true.id == 2 && false.id == 0
raise 'Integer#id not object_id' unless 7.id == 15
plain = Object.new
raise 'Object#id not object_id' unless plain.id == plain.object_id
class TestActorWithId; attr_reader :id; def initialize; @id = 3; end; end
raise 'own id replaced' unless TestActorWithId.new.id == 3
old_actors = [TestActorWithId.new, nil].map(&:id)
raise 'party slots not read as on Windows' unless old_actors == [3, 4]

# Other Ruby 1.8 methods.
raise 'Object#type not class' unless 5.type == Integer && 'a'.type == String && nil.type == NilClass
class TestWeather; attr_accessor :type; end
weather = TestWeather.new
weather.type = 3
raise 'own type replaced' unless weather.type == 3
raise 'RubyVM node type replaced' unless RubyVM::AbstractSyntaxTree.parse('1').type == :SCOPE
lines = []
text = "one\ntwo"
raise 'String#each not self' unless text.each { |line| lines << line }.equal?(text)
raise 'String#each not by lines' unless lines == ["one\n", 'two']
raise 'String#each enumerator' unless text.each.to_a == ["one\n", 'two']
raise 'Array#nitems' unless [1, nil, false, nil].nitems == 2
raise 'Array#indexes' unless [:a, :b, :c].indexes(0, 2) == [:a, :c] && [:a, :b].indices(1) == [:b]
raise 'Hash#indexes' unless({ a: 1, b: 2 }.indexes(:b, :x) == [2, nil] && { a: 1 }.indices(:a) == [1])
raise 'Array() changed' unless Array(5) == [5] && Array(nil) == [] && [*7] == [7]

# WF-RGSS clears $! after each scene (Ruby 1.8 allowed it).
wf = "def main\n  begin\n    run\n    $! = nil\n  rescue Exception\n    raise\n  end\nend\n$! = nil unless x\n"
fixed = HardRPGLegacyErrinfo.rewrite(wf)
raise 'errinfo clear not rewritten' if fixed.nil? || fixed.include?('$! =')
raise 'errinfo rewrite changed line count' unless fixed.count("\n") == wf.count("\n")
raise 'errinfo comparison touched' unless HardRPGLegacyErrinfo.rewrite('x if $! == nil').nil?
raise 'section without $! touched' unless HardRPGLegacyErrinfo.rewrite('a = nil').nil?
sections = [[1, 'WF', '', wf.dup], [2, 'Plain', '', 'p 1']]
HardRPGLegacyErrinfo.apply(sections)
raise 'apply did not rewrite' unless sections[0][3] == fixed && sections[1][3] == 'p 1'
RubyVM::InstructionSequence.compile(fixed)

# CACAO's Screenshot script (A New Game, issue 13): a class variable in a
# top-level `class << Graphics` is Object's, as in Ruby 1.9.
module ShotGraphics; def self.update; :drawn; end; end
shot = <<~RUBY
  module Shot; WAIT = 3; end
  class << ShotGraphics
    @@shot_count = 0
    alias _shot_update update
    def update
      _shot_update
      @@shot_count = Shot::WAIT if @@shot_count <= 0
      @@shot_count -= 1
    end
  end
  class << self; def shot_main; :main; end; end
RUBY
begin
  eval(shot, TOPLEVEL_BINDING, 'Shot')
  raise 'top-level class variable no longer raises'
rescue RuntimeError => error
  raise error unless error.message.include?('class variable access from toplevel')
end
fixed = HardRPGToplevelClassVars.rewrite(shot)
raise 'class variable block not wrapped' unless fixed&.include?("class Object; class << ShotGraphics\n")
raise 'class variable rewrite changed line count' unless fixed.count("\n") == shot.count("\n")
raise 'class << self wrapped' if fixed.include?('class Object; class << self')
eval(fixed, TOPLEVEL_BINDING, 'Shot')
3.times { ShotGraphics.update }
raise 'class variable not on Object' unless Object.class_variable_get(:@@shot_count) == 0
raise 'class << self block changed' unless shot_main == :main
inside = "class Foo\n  class << Bar\n    @@x = 1\n  end\nend\n"
raise 'nested class << touched' unless HardRPGToplevelClassVars.rewrite(inside).nil?
raise 'block without class variable touched' unless HardRPGToplevelClassVars.rewrite("class << X\n  def y; end\nend\n# @@\n").nil?
raise 'unparsable section touched' unless HardRPGToplevelClassVars.rewrite("class << X\n  @@x = (\n").nil?
Object.remove_class_variable(:@@shot_count)

# Ruby 1.8/1.9 trailing '%' and '%\n' in sprintf / format / printf / String#% (issue 32).
require 'stringio'
def check_sprintf(label, expected, actual)
  raise "#{label}: expected #{expected.inspect}, got #{actual.inspect}" unless expected == actual
end
check_sprintf('sprintf trailing %', ' 50%', sprintf('%3d%', 50))
check_sprintf('Kernel.sprintf trailing %', '100%', Kernel.sprintf('%3d%', 100))
check_sprintf('format trailing %', ' 50%', format('%3d%', 50))
check_sprintf('Kernel.format trailing %', ' 50%', Kernel.format('%3d%', 50))
check_sprintf('String#% trailing %', ' 50%', '%3d%' % 50)
check_sprintf('sprintf literal %', '%', sprintf('%'))
check_sprintf('sprintf triple trailing %', ' 50%%', sprintf('%3d%%%', 50))
check_sprintf('sprintf double trailing % untouched', ' 50%', sprintf('%3d%%', 50))
check_sprintf('sprintf % before newline', " 50%\nok", sprintf("%3d%\nok", 50))
check_sprintf('sprintf named hash trailing %', '7%', sprintf('%{n}%', n: 7))
sjis_fmt = "\x82\xa0%3d%".dup.force_encoding(Encoding::SHIFT_JIS)
check_sprintf('sprintf Shift-JIS trailing %', "\x82\xa0 50%".force_encoding(Encoding::SHIFT_JIS), sprintf(sjis_fmt, 50))
sio = StringIO.new
printf(sio, '%3d%', 42)
check_sprintf('printf IO trailing %', ' 42%', sio.string)
check_sprintf('sprintf stays private on Object', false, Object.new.respond_to?(:sprintf))
begin
  sprintf('%3d%q', 50)
  raise 'invalid format specifier did not raise'
rescue ArgumentError
  # expected
end

if RUBY_VERSION >= '3.4'
  puts "skipped: Ruby #{RUBY_VERSION} parses with Prism; run under Ruby 3.1 (the engine's) to 3.3"
  exit
end

def check(label, expected, actual)
  raise "#{label}: expected #{expected.inspect}, got #{actual.inspect}" unless expected == actual
end

def repair_and_eval(label, source, binding_ = binding)
  10.times do
    begin
      return eval(source, binding_, label)
    rescue SyntaxError => error
      repaired = HardRPGLegacySyntax.repair(source, error.message)
      raise "#{label}: no repair for #{error.message}" unless repaired
      check("#{label} line count", source.count("\n"), repaired.count("\n"))
      source = repaired
    end
  end
  raise "#{label}: did not converge"
end

# Iberia's load menu restarts its command loop after a cancelled deletion.
check('retry restarts a bare loop', [:retry, :finish], repair_and_eval('retry-menu', <<~RUBY))
  commands = [:retry, :finish]
  seen = []
  loop do
    command = commands.shift
    seen << command
    retry if command == :retry
    break
  end
  seen
RUBY

retry_each = "loop do\n  [1, 2].each do |i|\n    retry if i == 2\n  end\nend\n"
check('retry in a nested iterator keeps its diagnostic', nil,
      HardRPGLegacySyntax.repair(retry_each, 'retry-menu:3: Invalid retry'))

# PALETTA: MapNode parent lookup.
handlers = []
eval("handlers << proc { |a| return :early if a; :late }", TOPLEVEL_BINDING)
check('return in a top-level proc', :early, handlers[0].call(true))
check('proc without return', :late, handlers[0].call(false))
check('return through Proc#[]', :early, handlers[0][true])
check('break is not swallowed', LocalJumpError, (begin; proc { break }.call; rescue LocalJumpError => e; e.class; end))
def hardrpg_proc_in_method = [1, 2].each { |v| return v * 10 }
check('return in a block inside a live method', 10, hardrpg_proc_in_method)
check('Hash#index', 6, {4 => :a, 6 => :b}.index(:b))
check('Hash#index missing', nil, {4 => :a}.index(:c))

# The Endless Empty {0134}: begin/else with no rescue.
log = []
result = repair_and_eval('{0134}', <<~RUBY, binding)
  def endless_load(log)
    begin
      log << :body
    else
      log << :else
    end
    :done
  end
  endless_load(log)
RUBY
check('else result', :done, result)
check('else order', [:body, :else], log)
raised = begin
  repair_and_eval('{0135}', "begin\n  raise ArgumentError, 'x'\nelse\n  :else\nend\n")
rescue ArgumentError => error
  error.message
end
check('else re-raises', 'x', raised)

# VorlorN Section104: space between method name and argument list.
Color = Struct.new(:r, :g, :b) unless defined?(Color)
colors = repair_and_eval('Section104', <<~RUBY)
  a = Color.new (189, 225, 242)
  b = Color.new (5, 88, 168)
  c = [Color.new (1, 2, 3), (4)]
  [a, b, c]
RUBY
check('spaced call', [Color.new(189, 225, 242), Color.new(5, 88, 168),
                      [Color.new(1, 2, 3), 4]], colors)
check('grouping untouched', 'x = foo (a), b', HardRPGLegacySyntax.join_spaced_call('x = foo (a), b'))
check('quoted paren', 'foo("(", 2)', HardRPGLegacySyntax.join_spaced_call('foo ("(", 2)'))
check('keyword untouched', 'if (a, b)', HardRPGLegacySyntax.join_spaced_call('if (a, b)'))

# Modern Algebra's Advanced Text System (Desecration of Wings, issue 38):
# splat, block and ternary forms of the spaced call, in a `case` with an `else`.
ats = repair_and_eval('Section092', <<~'RUBY')
  class ATSHost
    def base(*args) args end
    def plain(x) "<#{x}>" end
    def run(text, *args)
      list = base (*args)
      stripped = text.gsub (/\n/) { "" }
      shown = text.empty? ? plain (text) : text
      kind = case args.size
             when 0 then :none
             else plain (args.size)
             end
      [list, stripped, shown, kind, [plain ("a"), plain (1)]]
    end
  end
  ATSHost.new.run("a\nb", 1, 2)
RUBY
check('spaced splat/block/ternary calls', [[1, 2], 'ab', "a\nb", '<2>', ['<a>', '<1>']], ats)
check('quoted spaced call untouched', 'x = "foo (*a)" + y(*b)',
      HardRPGLegacySyntax.join_spaced_call('x = "foo (*a)" + y (*b)'))
check('comment untouched', 'z(*a) # see foo (b)', HardRPGLegacySyntax.join_spaced_call('z (*a) # see foo (b)'))
check('symbol untouched', 'h = { :key (1) }', HardRPGLegacySyntax.join_spaced_call('h = { :key (1) }'))
check('nested comma joined', '[a.to_i(16), b]', HardRPGLegacySyntax.join_spaced_call('[a.to_i (16), b]'))
check('eval error leaves the section alone', nil, HardRPGLegacySyntax.repair(
  "x = foo (*a)\n", "(eval):1: syntax error, unexpected ')', expecting '='"))

# The same Advanced Text System builds its sound setters as eval strings;
# the engine retries a failing eval string with eval_code set.
setter = "def letter_se= (*args); @letter_se = set_sound_effect (*args); end"
check('eval string repaired', 'def letter_se= (*args); @letter_se = set_sound_effect(*args); end',
      HardRPGLegacySyntax.repair(setter, "(eval):1: syntax error, unexpected ')', expecting '='", true))
attr_code = "  def x= (*args)\n    old_val = self.x\n    super (*args)\n  end\n"
check('eval heredoc repaired', "  def x= (*args)\n    old_val = self.x\n    super(*args)\n  end\n",
      HardRPGLegacySyntax.repair(attr_code, "(eval):3: syntax error, unexpected ')', expecting '='", true))

# Ruby 1.8 `when x:` clauses.
kinds = repair_and_eval('Section010', <<~RUBY)
  [1, 2, 3].map do |n|
    case n
    when 1: :one
    when 2 : :two
    else :many
    end
  end
RUBY
check('when colon', [:one, :two, :many], kinds)

# Ruby 1.8 allowed comma-separated hash keys/values, including across lines.
# Finding Paradise's message shortcuts still use this form; desktop To the
# Moon already ships the equivalent explicit => pairs.
shortcuts = repair_and_eval('Section101', <<~'RUBY')
  shortcuts = {'\\.', '\\p[4]', '\\|', '\\p[20]',
               'with,comma', 'and } brace',
               "quoted\"key", "value", # preserve comments and line numbers
              }
  shortcuts
RUBY
check('legacy hash pairs', {'\\.' => '\\p[4]', '\\|' => '\\p[20]',
                            'with,comma' => 'and } brace', 'quoted"key' => 'value'}, shortcuts)
check('modern hash untouched', nil, HardRPGLegacySyntax.repair(
  "hash = {'key' => 'value'}\n", "Hash:1: syntax error, unexpected ',', expecting =>"))
check('odd legacy hash untouched', nil, HardRPGLegacySyntax.repair(
  "hash = {'key', 'value', 'odd'}\n", "Hash:1: syntax error, unexpected ',', expecting =>"))

# Ruby 1.8 `name (x).width` meant name(x).width (Finding Paradise's
# paragraph formatter, which also needs the Struct.new (...) syntax repair).
FakeSize = Struct.new(:width)
class FakeBitmap; def text_size(s) FakeSize.new(s.size * 10) end; end
fits = repair_and_eval('Section115', <<~'RUBY')
  Formatted = Struct.new (:lines, :bitmap)
  f = Formatted.new ([], FakeBitmap.new)
  substring = "Technician"
  wide = f.bitmap.text_size (substring).width > 50
  width = f.bitmap.text_size (substring).width
  [wide, width]
RUBY
check('spaced call after syntax repair', [true, 100], fits)
{
  "w = b.text_size (s).width\n" => "w = b.text_size(s).width\n",
  "x = foo (a)[0]" => "x = foo(a)[0]",
  "p (1 + 2).to_s" => "p(1 + 2).to_s",
  "y = bar (x).y.z(1)" => "y = bar(x).y.z(1)",
  "x = foo (a.b)" => nil, "x = foo(a).b" => nil, "y = foo (a) + 1" => nil,
  "p = v.is_a? (Integer) ? a..v : v" => "p = v.is_a?(Integer) ? a..v : v",
  "if Input.trigger? (Input::C) && ok then end" => "if Input.trigger?(Input::C) && ok then end",
  "q = m (:x) || $@" => "q = m(:x) || $@", "t = a ? (b) : c" => nil, "u = f (q) ?a : 1" => nil,
  "return (x).y" => nil, "s = \"text_size (x).width\"" => nil, "if (a).b then end" => nil,
}.each { |source, want| check("spaced call #{source.inspect}", want, HardRPGSpacedCall.rewrite(source)) }
scripts = [[1, 'A', '', "v = foo (a).b\n"], [2, 'B', '', "v = foo(a).b\n"]]
HardRPGSpacedCall.apply(scripts)
check('spaced call applied', ["v = foo(a).b\n", "v = foo(a).b\n"], scripts.map { |x| x[3] })

# RGSS1 sections need not be valid UTF-8: Pokemon Uranium has Latin-1 text,
# and the regexp checks raised ArgumentError at boot.
latin = "# caf\xE9\nv = foo (a).b\n".dup.force_encoding(Encoding::UTF_8)
check('spaced call on invalid UTF-8', "# caf\xE9\nv = foo(a).b\n".b, HardRPGSpacedCall.rewrite(latin)&.b)
check('errinfo on invalid UTF-8', nil, HardRPGLegacyErrinfo.rewrite("# caf\xE9 $!\n".dup.force_encoding(Encoding::UTF_8)))

# Ruby 1.8 / 1.9 top-level TRUE, FALSE and NIL constants.
raise 'TRUE/FALSE/NIL constants missing' unless TRUE == true && FALSE == false && NIL.nil?

# Ruby 1.9 trailing comma after a command's last argument (The Last
# Sovereign {0212}, issue 39): `return "X",` before `end` returned "X".
busts = repair_and_eval('{0212}', <<~'RUBY')
  pick = ->(name) {
    if ["Support Allies", "Support Servants"].include?(name)
      return "SimonGreenHealHealing", # keep "comments, too",

    end
    nil
  }
  config = {
    "Sho" => "ShoWand",
    "Attack" => "VariaStab",
  }
  [pick.("Support Allies"), pick.("Attack"), config.size]
RUBY
check('trailing comma return', ["SimonGreenHealHealing", nil, 2], busts)
check('trailing comma in string untouched', nil, HardRPGLegacySyntax.repair(
  "if x\n  y = 'a,\nend\n", "T:3: syntax error, unexpected `end'"))
check('code end skips comment', 8, HardRPGLegacySyntax.code_end('return a, # b,'))

# A section that fails for another reason gets no rewrite.
check('unrelated error', nil, HardRPGLegacySyntax.repair("x = (\n", "{0001}:1: syntax error, unexpected end-of-input"))
puts 'legacy Ruby compatibility checks passed'
