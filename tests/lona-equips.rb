# Check HardRPGLonaEquips (launcher/vxace_map_speedups.rb): it hands LonaRPG's Game_Actor#equips to
# the engine only with the game's own text for the wrapper, the anti-crash loop, the aliased base
# method and Game_BaseItem#object, and says whether object may be read in C.
require 'tmpdir'
require 'fileutils'
src = File.read(File.expand_path('../launcher/native_events.rb', __dir__), encoding: 'UTF-8')
eval("module HardRPGNative\n#{src[/  module Norm.*?\n  end\n/m]}\nend")
module Graphics; def self.update; end; end
module Kernel; private def rgss_main; end; end
$RGSS_SCRIPTS = []
require_relative '../launcher/vxace_map_speedups'

def check(label, ok)
  raise "#{label} failed" unless ok
end

module RPG; class Skill; end; class Item; end; class Weapon; end; class Armor; end; end

# The game's text, line endings and indentation as in its files.
BASE_ITEM = "class Game_BaseItem\r\n\tattr_accessor :item_id\r\n\tdef initialize\r\n\t\t@class = nil\r\n\t\t@item_id = 0\r\n\tend\r\n" \
            "  def is_skill?;   @class == RPG::Skill;   end\r\n  def is_item?;    @class == RPG::Item;    end\r\n" \
            "  def is_weapon?;  @class == RPG::Weapon;  end\r\n  def is_armor?;   @class == RPG::Armor;   end\r\n" \
            "  def object\r\n    return $data_skills[@item_id]  if is_skill?\r\n    return $data_items[@item_id]   if is_item?\r\n" \
            "    return $data_weapons[@item_id] if is_weapon?\r\n    return $data_armors[@item_id]  if is_armor?\r\n" \
            "    return nil\r\n  end\r\nend\r\n"
ACTOR = "class Game_Actor\n\tdef initialize(e)\n\t\t@equips = e\n\tend\n\tdef equips\n\t\t@equips.collect {|item| item.object }\n\tend\nend\n"
ACE = "class Game_Actor\r\n  alias game_actor_equips_aee equips\r\n  def equips\r\n    anti_crash_equips\r\n" \
      "    return game_actor_equips_aee\r\n  end\r\n  \r\n  def anti_crash_equips\r\n    for i in 0...@equips.size\r\n" \
      "      next unless @equips[i].nil?\r\n      @equips[i] = Game_BaseItem.new\r\n    end\r\n  end\r\nend\r\n"

installed = []
HardRPGNative.define_singleton_method(:lona_equips_install) { |*a| installed << a; true }

def load_game(dir, files)
  Object.send(:remove_const, :Game_Actor) if defined?(Game_Actor)
  Object.send(:remove_const, :Game_BaseItem) if defined?(Game_BaseItem)
  files.each do |name, text|
    path = File.join(dir, 'Data', 'Scripts', 'Frames', name)
    File.binwrite(path, text)
    eval(text, TOPLEVEL_BINDING, path, 1)
  end
  HardRPGLonaEquips.instance_variable_set(:@status, nil)
  HardRPGLonaEquips.instance_variable_set(:@sources, nil)
  HardRPGLonaEquips.install
  HardRPGLonaEquips.status
end

Dir.mktmpdir do |dir|
  FileUtils.mkdir_p(File.join(dir, 'Data', 'Scripts', 'Frames'))
  game = [['20_Game_BaseItem.rb', BASE_ITEM], ['25_Game_Actor.rb', ACTOR], ['119_ACE_Equip.rb', ACE]]

  check('on with the game text', load_game(dir, game) == 'on')
  a = installed.last
  check('install arguments', a[0] == Game_Actor && a[1] == Game_BaseItem &&
                             a[2] == [RPG::Skill, RPG::Item, RPG::Weapon, RPG::Armor] && a[3] == :__hardrpg_equips_ruby)
  # The Ruby method is still there under the alias, and gives the game's result.
  $data_skills = [nil, :fire]; $data_items = []; $data_weapons = [nil, nil, :sword]; $data_armors = []
  s = Game_BaseItem.new; s.instance_variable_set(:@class, RPG::Skill); s.item_id = 1
  w = Game_BaseItem.new; w.instance_variable_set(:@class, RPG::Weapon); w.item_id = 2
  actor = Game_Actor.new([s, nil, w])
  check('ruby alias', actor.send(:__hardrpg_equips_ruby) == [:fire, nil, :sword])
  check('anti crash filled the slot', actor.instance_variable_get(:@equips)[1].is_a?(Game_BaseItem))

  n = installed.size
  check('object changed: object in Ruby',
        load_game(dir, [['20_Game_BaseItem.rb', BASE_ITEM.sub('return nil', 'return 0')], *game[1..]]) == 'on (object in Ruby)' &&
        installed.last[2].nil?)
  check('is_skill? changed: object in Ruby',
        load_game(dir, [['20_Game_BaseItem.rb', BASE_ITEM.sub('@class == RPG::Skill', '@class.equal?(RPG::Skill)')], *game[1..]]) ==
        'on (object in Ruby)')
  n = installed.size
  check('other wrapper: off', load_game(dir, [game[0], game[1], ['119_ACE_Equip.rb', ACE.sub("    anti_crash_equips\r\n    return", "    anti_crash_equips; 1\r\n    return")]]).start_with?('off'))
  check('other anti crash: off', load_game(dir, [game[0], game[1], ['119_ACE_Equip.rb', ACE.sub('Game_BaseItem.new', 'nil')]]).start_with?('off'))
  check('other base: off', load_game(dir, [game[0], ['25_Game_Actor.rb', ACTOR.sub('item.object', 'item')], game[2]]).start_with?('off'))
  check('no wrapper: off', load_game(dir, game[0..1]).start_with?('off'))
  check('nothing installed when off', installed.size == n)
end
puts 'lona-equips: ok'
