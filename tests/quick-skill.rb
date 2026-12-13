module Graphics; end
# VX Ace QuickSkill resolves events during input. A self-stunned caster
# falls through to the stock command selector even if the fight just ended.
require_relative '../launcher/rgss_extensions'

class Scene_Battle
  attr_reader :rewards, :scene

  def initialize
    @scene = self
    @returns = [:map]
    @phase = :input
    @rewards = 0
  end

  def scene_changing?
    @scene != self
  end

  def next_command
    @phase = :turn
  end

  def judge
    return unless @phase && @dead
    @rewards += 1
    @scene = @returns.pop
    @phase = nil
  end
end

HardRPGCompat.run
raise 'patched a stock battle' if Scene_Battle.method_defined?(:hzm_vxa_quickSkill_next_command)

class Scene_Battle
  alias hzm_vxa_quickSkill_next_command next_command

  def hzm_vxa_quickSkill_run(lethal)
    @dead = lethal
    judge
  end

  def next_command(lethal)
    hzm_vxa_quickSkill_run(lethal)
    hzm_vxa_quickSkill_next_command
  end
end

2.times { HardRPGCompat.run }
2.times do
  battle = Scene_Battle.new
  raise 'lost normal turn' unless battle.next_command(false) == :turn
  battle.next_command(true)
  battle.judge # final check in Scene_Battle.update
  raise 'victory was repeated' unless battle.rewards == 1 && battle.scene == :map
end
puts 'quick-skill: ok'
