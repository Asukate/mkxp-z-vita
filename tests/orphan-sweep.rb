# Check HardRPGOrphanSweep (launcher/rgss_extensions.rb) against Princess of Zeven's menu (issue 52):
# the menu never disposes its heroine sprites and makes a new pair each time it comes back from Equip.
# The pair a scene left behind must be collected when the next scene starts; a sprite still in use, or
# one belonging to a scene on the call stack, must stay; a scene that disposes everything costs no GC.
# Usage: ruby tests/orphan-sweep.rb
LIVE = {}
class Sprite
  attr_accessor :visible
  def initialize(*)
    @visible = true
    @disposed = false
    LIVE[object_id] = true
    ObjectSpace.define_finalizer(self, Sprite.forget(object_id))
  end
  def self.forget(id) = proc { LIVE.delete(id) }
  def dispose = (@disposed = true)
  def disposed? = @disposed
end
module Graphics
  def self.transition(*args) = args
end
class Plane
  attr_reader :viewport
  def initialize(viewport) = @viewport = viewport
end
class Window
  attr_reader :viewport
  def initialize(viewport) = @viewport = viewport
end
module SceneManager
  @stack = []
  class << self
    attr_reader :scene
    def call(klass) = (@stack.push(@scene); @scene = klass.new)
    def goto(klass) = (@scene = klass.new)
    def return = (@scene = @stack.pop)
  end
end
require_relative '../launcher/rgss_extensions'

def check(label, ok)
  raise "#{label} failed" unless ok
end

# Didnapper's F12 script aliases transition AFTER the engine preloads. Games
# also wrap the constructors this way. Each alias must reach the native method.
class << Graphics
  alias_method :pause_transition, :transition
  def transition(...) = pause_transition(...)
end
[Sprite, Plane, Window].each do |klass|
  klass.class_eval do
    alias_method :game_initialize, :initialize
    def initialize(...) = game_initialize(...)
  end
end
check('game transition receives arguments and result', Graphics.transition(20) == [20])
check('plane alias reaches initialize', Plane.new(4).viewport == 4)
check('window alias reaches initialize', Window.new(5).viewport == 5)

class Scene_Map
  attr_reader :hud
  def start = (@hud = Sprite.new) # kept for the whole map, never disposed
end
class Scene_Menu
  attr_reader :body
  def start = (@body = Sprite.new) # never disposed, like the game
end
class Scene_Equip
  def start = (@w = Sprite.new; @w.dispose) # disposes what it makes
end

# Each scene starts the way RGSS does: start, then Graphics.transition. Kept in methods so the host
# Ruby's conservative stack scan does not see the sprites.
def run(scene)
  scene.start
  Graphics.transition
end

def flow
  SceneManager.goto(Scene_Map)
  run(SceneManager.scene)
  SceneManager.call(Scene_Menu)
  run(SceneManager.scene)
  menu = SceneManager.scene
  first = menu.body.object_id
  SceneManager.call(Scene_Equip)
  run(SceneManager.scene)
  [first, menu.object_id]
end

first, = flow
check('menu sprites stay while the menu is on the call stack', LIVE[first] && HardRPGOrphanSweep.sweeps == 0)

def back_to_menu_then_map
  SceneManager.return
  run(SceneManager.scene) # the menu starts again and drops its first pair
  sweeps = HardRPGOrphanSweep.sweeps
  SceneManager.return
  run(SceneManager.scene) # back on the map
  sweeps
end

sweeps_in_menu = back_to_menu_then_map
check('no collection while the leaking scene is still the current one', sweeps_in_menu == 0)
check('one collection when the map starts again', HardRPGOrphanSweep.sweeps == 1)
check('the menu pairs are gone', !LIVE[first] && LIVE.size == 1)
check('the map HUD stays', LIVE[SceneManager.scene.hud.object_id])

def plain_transitions = 3.times { Graphics.transition }
plain_transitions
check('nothing left behind: no further collections', HardRPGOrphanSweep.sweeps == 1)
puts 'orphan-sweep: ok'
