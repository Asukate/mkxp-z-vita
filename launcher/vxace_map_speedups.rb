# VX Ace map speedups (preload). Installed at the game's first frame, once every script section has
# run, and only where the game's code is the code each speedup was written for.
#
# Set $hardrpg_vxace_map_speedups = false in a per-game shim to keep every method as the game has it.

# What the script checks found, kept per game (by the scripts' checksum): checking a big game's
# scripts takes 1-3 s on the Vita, and its scripts do not change between plays. Only what the
# scripts say is kept; whether methods are still native is checked on every start.
require 'zlib' unless defined?(Zlib)

module HardRPGVXAceScanCache
  # Change it whenever a check's result for the same scripts can change (13: HardRPGJetPath took Jet's
  # plain pathfinder; HardRPGOffscreenSprites supports CanariAlternate Multilayer, Star Aura, and MINTO
  # Light guards), or games keep the old answer.
  VERSION = 13
  MAX_GAMES = 64

  @data = nil
  @key = nil
  @dirty = false
  class << self
    def path
      $hardrpg_vxace_scan_cache || 'ux0:/data/hardrpg/cache/vxace-map-speedups.dat'
    end

    def key
      @key = nil unless @key_for.equal?($RGSS_SCRIPTS)
      @key_for = $RGSS_SCRIPTS
      @key ||= begin
        crc = 0
        bytes = 0
        ($RGSS_SCRIPTS || []).each do |section|
          next unless section.is_a?(Array) && section[3].is_a?(String)
          crc = Zlib.crc32(section[3], crc)
          bytes += section[3].bytesize
        end
        "#{VERSION}:#{crc}:#{bytes}"
      end
    end

    def entries
      return @data if @data
      @data = (Marshal.load(File.binread(path)) rescue nil) if path && File.file?(path)
      @data = {} unless @data.is_a?(Hash)
      @data
    end

    # The kept result for name, or the block's result, kept for next time. A check that raised
    # keeps nothing.
    def fetch(name)
      entry = entries[key]
      return entry[name] if entry.is_a?(Hash) && entry.key?(name)
      value = yield
      (entries[key] = entry.is_a?(Hash) ? entry : {})[name] = value
      @dirty = true
      value
    end

    def save
      return unless @dirty && path
      @dirty = false
      data = entries
      data.delete(data.keys.find { |k| k != key }) while data.size > MAX_GAMES
      dir = File.dirname(path)
      [File.dirname(dir), dir].each { |d| Dir.mkdir(d) unless File.directory?(d) }
      File.binwrite("#{path}.tmp", Marshal.dump(data))
      File.rename("#{path}.tmp", path)
    rescue StandardError, NotImplementedError
      nil
    end
  end
end

# Map refresh filter. The default Game_Variables#[]= asks for a map refresh on every write, and a
# refresh checks every page of every event on the map. Clock and HUD scripts write variables every
# frame, so a busy map was refreshed every frame (A New Game: 111 events, a quarter of the frame).
# A refresh can only change which page an event shows, and only a page condition or the game's own
# refresh code reads variables there. So a write asks for a refresh only when the value changed and
# a page condition on the current map reads that variable. Off when the variable or event page code
# is not the default, or when the game's own refresh code mentions variables.
module HardRPGRefreshFilter
  STOCK = {
    'Game_Variables#[]=' => "def []=(variable_id, value)\n@data[variable_id] = value\non_change",
    'Game_Variables#on_change' => "def on_change\n$game_map.need_refresh = true",
    'Game_Event#conditions_met?' => <<~'RUBY'.chomp,
      def conditions_met?(page)
      c = page.condition
      if c.switch1_valid
      return false unless $game_switches[c.switch1_id]
      end
      if c.switch2_valid
      return false unless $game_switches[c.switch2_id]
      end
      if c.variable_valid
      return false if $game_variables[c.variable_id] < c.variable_value
      end
      if c.self_switch_valid
      key = [@map_id, @event.id, c.self_switch_ch]
      return false if $game_self_switches[key] != true
      end
      if c.item_valid
      item = $data_items[c.item_id]
      return false unless $game_party.has_item?(item)
      end
      if c.actor_valid
      actor = $game_actors[c.actor_id]
      return false unless $game_party.members.include?(actor)
      end
      return true
    RUBY
  }.freeze
  # Methods a refresh runs. The game's own versions of these, and of whatever they call, must not
  # read variables.
  REFRESH_PATH = %w[Game_Map#refresh Game_Map#refresh_tile_events Game_Event#refresh Game_Event#find_proper_page
                    Game_Event#setup_page Game_Event#setup_page_settings Game_Event#clear_page_settings
                    Game_CommonEvent#refresh Game_CommonEvent#active?].freeze
  # Default text of the refresh path, so that only a game's changes are searched.
  REFRESH_STOCK = {
    'Game_Map#refresh' => "def refresh\n@events.each_value {|event| event.refresh }\n" \
                          "@common_events.each {|event| event.refresh }\nrefresh_tile_events\n@need_refresh = false",
    'Game_Map#refresh_tile_events' => "def refresh_tile_events\n@tile_events = @events.values.select {|event| event.tile? }",
    'Game_Event#refresh' => "def refresh\nnew_page = @erased ? nil : find_proper_page\n" \
                            "setup_page(new_page) if !new_page || new_page != @page",
    'Game_Event#find_proper_page' => "def find_proper_page\n@event.pages.reverse.find {|page| conditions_met?(page) }",
    'Game_CommonEvent#refresh' => "def refresh\nif active?\n@interpreter ||= Game_Interpreter.new\nelse\n@interpreter = nil\nend",
    'Game_CommonEvent#active?' => "def active?\n@event.parallel? && $game_switches[@event.switch_id]",
  }.freeze
  # Classes whose methods a refresh can reach (RPG::Event reads as "RPG" to the normalizer).
  SCAN_CLASSES = %w[Game_Map Game_Event Game_Character Game_CharacterBase Game_CommonEvent RPG].freeze

  @status = nil
  @key = nil
  @ids = nil

  class << self
    attr_reader :status

    # {"Class#name" => [[text, section index], ...]} for the given classes, from the script sections
    # that open one of them. Parsing every section of a big game takes seconds on the Vita (BLACK
    # SOULS II: 224 sections, ~5 s), so only those sections are parsed, each at most once.
    def definitions(scripts, classes = nil)
      @parsed = {} unless @parsed_for.equal?(scripts)
      @parsed_for = scripts
      pattern = classes && /\b(?:class|module)\s+(?:::)?(?:#{classes.map { |c| Regexp.escape(c) }.join('|')})\b/
      out = Hash.new { |h, k| h[k] = [] }
      scripts.each_with_index do |section, i|
        next unless section.is_a?(Array) && section[3].is_a?(String)
        text = section[3]
        next unless text.include?('def ') && (pattern.nil? || text.match?(pattern))
        methods = (@parsed[i] ||= HardRPGNative::Norm.methods(text))
        methods.each do |key, (body, _)|
          next if classes && !classes.include?(key.split('#', 2)[0])
          out[key] << [body, i]
        end
      end
      out
    end

    # keys: the stock methods to compare; path: also search the game's refresh code.
    def check(defs, keys = STOCK.keys, path = keys.size == STOCK.size)
      keys.each do |key|
        list = defs[key]
        return "off (no #{key})" if list.empty?
        return "off (custom #{key})" unless list.all? { |t, _| t == STOCK[key] }
      end
      return 'on' unless path
      # The game's own refresh code, and every method of the same name as something it calls.
      seen = {}
      queue = REFRESH_PATH.map { |k| k.split('#', 2)[1] }
      until queue.empty?
        name = queue.shift
        next if seen[name]
        seen[name] = true
        defs.each do |key, list|
          next unless key.end_with?("##{name}") && SCAN_CLASSES.include?(key.split('#', 2)[0])
          list.each do |text, _|
            next if REFRESH_STOCK[key] == text || STOCK[key] == text
            return "off (#{key} reads variables)" if text =~ /variable/i
            text.scan(/(?<![@$:\w])([a-z_]\w*[?!]?)/) { |(word)| queue << word unless seen[word] }
          end
        end
      end
      'on'
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false
      return @status = 'off (not VX Ace)' unless Kernel.respond_to?(:rgss_main, true)
      return @status = 'off (no native events)' unless defined?(HardRPGNative::Norm)
      return @status = 'off (no Game_Variables)' unless defined?(Game_Variables) && defined?(Game_Event)
      scripts = $RGSS_SCRIPTS || []
      @status = HardRPGVXAceScanCache.fetch(:refresh_filter) do
        status = check(definitions(scripts, %w[Game_Variables]), STOCK.keys.grep(/\AGame_Variables#/))
        status = check(definitions(scripts, %w[Game_Event]), ['Game_Event#conditions_met?'], false) if status == 'on'
        status = check(definitions(scripts, SCAN_CLASSES + %w[Game_Variables])) if status == 'on'
        status
      end
      return @status unless @status == 'on'
      Game_Variables.class_eval do
        def []=(variable_id, value)
          old = @data[variable_id]
          @data[variable_id] = value
          on_change if HardRPGRefreshFilter.refresh?(variable_id, old, value)
        end
      end
      @status
    rescue StandardError => e
      @status = "off (#{e.class})"
    end

    # True when this write can change an event's page on the current map.
    def refresh?(id, old, value)
      return true if $hardrpg_refresh_filter_off
      return false if old == value && (value.is_a?(Integer) || value.nil?)
      ids = page_condition_ids
      ids.nil? || ids[id]
    end

    # Variable ids read by a page condition of an event on the map now set up; nil when unknown.
    def page_condition_ids
      map = $game_map
      return nil unless map
      events = map.instance_variable_get(:@events)
      return nil unless events.is_a?(Hash)
      key = [map.map_id, events.object_id, events.size]
      return @ids if key == @key
      ids = {}
      events.each_value do |ev|
        data = ev.instance_variable_get(:@event)
        return nil unless data.respond_to?(:pages)
        data.pages.each do |page|
          c = page.condition
          ids[c.variable_id] = true if c.variable_valid
        end
      end
      @key = key
      @ids = ids
    end
  end
end

# KNS "animation character chips" ({N} in a character file name): its Sprite_Character#update_src_rect
# matched the file name against a regular expression for every character sprite on every frame (a
# third of the frame in A New Game). The same method, with the match kept until the name changes.
module HardRPGAnimeChipSpeedup
  KNS = <<~'RUBY'.chomp
    def update_src_rect
    if @character_name && @character_name =~ /\{(\d+)\}/
    index = @character.anime_frame %= $1.to_i
    sx, sy = (index % 6) * @cw, (index / 6) * @ch
    self.src_rect.set(sx, sy, @cw, @ch)
    else
    kns_update_src_rect
    end
  RUBY

  @status = nil
  class << self
    attr_reader :status

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false
      return @status = 'off (no script)' unless defined?(Sprite_Character) && defined?(HardRPGNative::Norm)
      um = (Sprite_Character.instance_method(:update_src_rect) rescue nil)
      return @status = 'off (no script)' unless um && um.owner == Sprite_Character && um.source_location
      return @status = 'off (no script)' unless Sprite_Character.method_defined?(:kns_update_src_rect)
      file, line = um.source_location
      index = file.to_s[/\A\{(\d+)\}\z/, 1] || file.to_s[/\A(\d+):/, 1]
      section = index && ($RGSS_SCRIPTS || [])[index.to_i]
      return @status = 'off (no script)' unless section.is_a?(Array) && section[3].is_a?(String)
      text, at = HardRPGNative::Norm.methods(section[3])['Sprite_Character#update_src_rect']
      return @status = 'off (other script)' unless text == KNS && at == line
      Sprite_Character.class_eval do
        def update_src_rect
          name = @character_name
          if name
            if name != @hardrpg_kns_name
              @hardrpg_kns_name = name.dup
              @hardrpg_kns_frames = name =~ /\{(\d+)\}/ ? $1.to_i : nil
            end
            frames = @hardrpg_kns_frames
          end
          if frames
            index = @character.anime_frame %= frames
            sx, sy = (index % 6) * @cw, (index / 6) * @ch
            self.src_rect.set(sx, sy, @cw, @ch)
          else
            kns_update_src_rect
          end
        end
      end
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# Unchanged switch writes. The default Game_Switches#[]= and Game_SelfSwitches#[]= ask for a map
# refresh on every write, also when the switch already had that value. Distance and proximity scripts
# set self switches for every event on every frame (A New Game: a refresh every frame). Writing the
# same true, false or nil again now changes nothing, so it asks for nothing; any other write is as
# before. Off for a class whose []= is not the default.
module HardRPGSwitchSkip
  STOCK = {
    'Game_Switches' => "def []=(switch_id, value)\n@data[switch_id] = value\non_change",
    'Game_SelfSwitches' => "def []=(key, value)\n@data[key] = value\non_change",
  }.freeze

  @status = nil
  class << self
    attr_reader :status

    def check(defs, cname)
      list = defs["#{cname}#[]="]
      return 'off (none)' if list.empty?
      return 'off (custom)' unless list.all? { |t, _| t == STOCK[cname] }
      'on'
    end

    def same?(old, value)
      (value.nil? || value == true || value == false) && old.equal?(value)
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false
      return @status = 'off (not VX Ace)' unless Kernel.respond_to?(:rgss_main, true)
      return @status = 'off (no native events)' unless defined?(HardRPGNative::Norm)
      found = HardRPGVXAceScanCache.fetch(:switch_skip) do
        defs = HardRPGRefreshFilter.definitions($RGSS_SCRIPTS || [], STOCK.keys)
        STOCK.keys.map { |cname| [cname, check(defs, cname)] }.to_h
      end
      out = {}
      STOCK.each_key do |cname|
        next out[cname] = 'off (none)' unless Object.const_defined?(cname)
        out[cname] = found[cname] || 'off (none)'
        next unless out[cname] == 'on'
        # Crash rescue wraps Game_SelfSwitches methods to see changes; a changed value still calls
        # the wrapped on_change, and an unchanged one changes nothing to save.
        Object.const_get(cname).class_eval do
          def []=(key, value)
            old = @data[key]
            @data[key] = value
            on_change unless HardRPGSwitchSkip.same?(old, value)
          end
        end
      end
      @status = out.map { |k, v| "#{k} #{v}" }.join(', ')
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# Note formulas compiled once. Two popular scripts by Hoshigata (星潟) read formulas from the notes of
# equipment, states and actors, and run them with eval on every stat read: "能力値増加特徴" (stat bonus
# features, Game_BattlerBase#ppf_param_plus) and "条件特徴付与" (conditional features,
# Game_Battler#add_fo_by_condition). Every max HP read evals one formula per feature object, and a
# missing tag still evals "0". A battle reads stats thousands of times a second (status window,
# gauges, damage), and eval compiles its text each time: three quarters of N.P.C. Dreams' battle
# time, with 400-700 ms stalls at every action. Here a number is read once, and any other formula
# becomes a method of the same class, compiled once, so it runs with the same self and constants.
# A formula that names one of the method's local variables (or could depend on where it runs) is
# still eval'ed in place, as before. Only when the game's methods are exactly these scripts' text.
#
# The conditional features list is also built once per stat read. A stat read (param, xparam,
# sparam) asks for the feature objects three to five times, and each time every condition runs; a
# condition on HP (hp_rate) reads max HP, which builds the list again. Within one stat read nothing
# can change, so the first list is kept until that read returns. Only when every condition in the
# database is a plain query (no assignment, rand, or ! method): those give the same answer each time.
module HardRPGNoteEval
  STOCK = {
    'Game_BattlerBase#ppf_param_plus' => <<~'RUBY'.chomp,
      def ppf_param_plus(type,param_id)
      data = 0
      feature_objects.each {|f|
      case type
      when 0..3
      text = f.ex_p_data[0 + type][param_id]
      if text
      sub_data = eval(f.ex_p_data[0 + type][param_id])
      data += sub_data if sub_data
      end
      next unless $game_party.in_battle
      text = f.ex_p_data[4 + type][param_id]
      if text
      sub_data = eval(text)
      data += sub_data if sub_data
      end
      when 4..5
      text = f.ex_r_data[type - 4][param_id]
      if text
      sub_data = eval(f.ex_r_data[type - 4][param_id])
      data += sub_data if sub_data
      end
      next unless $game_party.in_battle
      text = f.ex_r_data[type - 2][param_id]
      if text
      sub_data = eval(text)
      data += sub_data if sub_data
      end
      end}
      data / (type == 0 ? 1 : 100.0)
    RUBY
    'Game_Battler#add_fo_by_condition' => <<~'RUBY'.chomp,
      def add_fo_by_condition(fo)
      fa = []
      @add_fo_by_condition_flag = true
      fo.each {|f| f.add_fo_by_condition.each {|a|
      f = $data_armors[a[0]]
      fa.push(f) if f && eval(a[1])}}
      @add_fo_by_condition_flag = nil
      fo + fa
    RUBY
    # "最大レベル限界突破特徴" (level cap break): every actor stat read evals one note per feature object
    # (BLACK SOULS II: 5% of a battle's Ruby time).
    'Game_Actor#olextend_data_2' => <<~'RUBY'.chomp,
      def olextend_data_2
      data = 100
      feature_objects.each {|f| data += eval(f.olv_extend) - 100}
      return 0 if data == 0
      data = data.to_f / 100
      return data
    RUBY
    # "防御状態無視" (void guard): each guard check evals a note per feature object and per skill
    # of the attacker, nearly always "0" (BLACK SOULS II: 5% of its slowest battle frames).
    'Game_Battler#void_guard_check' => <<~'RUBY'.chomp,
      def void_guard_check(user, item)
      return false if !user or !item
      pec = user.feature_objects.inject(0) {|result, f| result += eval(f.f_void_guard_rate)}
      pec += eval(item.is_void_guard_rate)
      pec += user.skills.inject(0) {|result, s| result += eval(s.f_void_guard_rate)} if user.actor? && V_GUARD::S_VAL
      pec > rand(100)
    RUBY
    'Game_Actor#feature_objects' => <<~'RUBY'.chomp,
      def feature_objects
      if @add_fo_by_condition_flag
      return feature_objects_add_fo_by_condition
      else
      add_fo_by_condition(feature_objects_add_fo_by_condition)
      end
    RUBY
  }.freeze
  # Local variables of the two methods, and words whose meaning depends on the place they run.
  IN_PLACE = /(?<![.@$:\w])(?:type|param_id|data|f|text|sub_data|fo|fa|a|binding|local_variables|
               __method__|__LINE__|__FILE__|caller|return|yield|super|block_given\?)(?![\w?!])/x
  NUMBER = /\A\s*-?(?:0|[1-9]\d*)(?:\.\d+)?\s*\z/
  LIMIT = 512
  SEEN_LIMIT = 65536
  IN_PLACE_MARK = :in_place
  # Words that make a condition more than a query.
  NOT_A_QUERY = /(?<![=!<>])=(?![=~])|<<|\w!(?!=)|\brand\b|Random|\$game_temp|SceneManager|\bp\b|print|puts/

  @status = nil
  @cache = {}.compare_by_identity
  @seen = {}.compare_by_identity
  @numbers = {}.compare_by_identity
  class << self
    attr_reader :status

    # The number a note formula string is when it is a plain number, else false (the caller
    # evals it in place). Looked up by identity: notes keep their strings.
    def number(text)
      v = @numbers[text]
      return v unless v.nil?
      v = text.is_a?(String) && text.match?(NUMBER) ? (text.include?('.') ? Float(text) : Integer(text, 10)) : false
      @numbers[text] = v if @numbers.size < SEEN_LIMIT
      v
    end

    # The formula's value, or the block's (an eval in the calling method) when it must run in place.
    # The note strings are the same objects on every call (each item keeps its parsed notes), so
    # they are looked up by identity first: hashing the text was a fifth of the battle time.
    def value(obj, owner, text)
      entry = @seen[owner]&.[](text)
      if entry.nil?
        entry = @cache[owner]&.[](text) || compile(owner, text)
        seen = (@seen[owner] ||= {}.compare_by_identity)
        seen[text] = entry if seen.size < SEEN_LIMIT
      end
      return entry if entry.is_a?(Numeric)
      return yield(text) if entry.equal?(IN_PLACE_MARK)
      obj.__send__(entry)
    end

    def compile(owner, text)
      table = (@cache[owner] ||= {})
      return IN_PLACE_MARK if !text.is_a?(String) || table.size >= LIMIT
      table[text.dup.freeze] =
        if text.match?(NUMBER)
          text.include?('.') ? Float(text) : Integer(text, 10)
        elsif text.match?(IN_PLACE) || text.include?("\n")
          IN_PLACE_MARK
        else
          name = :"hardrpg_note_formula_#{owner.name.downcase}_#{table.size}"
          begin
            owner.class_eval("def #{name}\n#{text}\nend", '(note formula)', 0)
            name
          rescue SyntaxError
            IN_PLACE_MARK # the in-place eval raises it, as before
          end
        end
    end

    # Every conditional feature formula in the database, as create_add_fo_by_condition reads them.
    def conditions
      word = defined?(AddFOCondition::Word) ? AddFOCondition::Word : nil
      return nil unless word.is_a?(String)
      pattern = /<#{word}[:：](\d+),(\S+)>/
      found = []
      [$data_actors, $data_classes, $data_weapons, $data_armors, $data_states, $data_enemies].each do |list|
        return nil unless list.is_a?(Array)
        list.each do |item|
          next unless item.respond_to?(:note) && item.note.is_a?(String)
          item.note.each_line { |l| found << $2.to_s if pattern =~ l }
        end
      end
      found
    end

    def install_feature_memo(found)
      list = conditions
      return false unless list && list.none? { |c| c.match?(NOT_A_QUERY) || c.match?(IN_PLACE) }
      %w[Game_Actor Game_Enemy].each do |cname|
        section = found["#{cname}#feature_objects"]
        return false unless section && current?(cname, :feature_objects, section)
      end
      # The conditional list is also kept between calls (see StateEpoch): reused while no
      # battler, party, variable or switch changed since, and the base list is the same objects.
      text = <<~RUBY
        def feature_objects
        if @add_fo_by_condition_flag
        return (@hardrpg_feature_memo ? (@hardrpg_feature_base ||= feature_objects_add_fo_by_condition).dup : feature_objects_add_fo_by_condition)
        else
        memo = @hardrpg_feature_memo
        return memo.dup if memo && !memo.equal?(true)
        base = feature_objects_add_fo_by_condition
        c = @hardrpg_fo_cache
        if c && c[0] == $hardrpg_state_epoch && HardRPGNoteEval.same_list?(c[1], base)
        list = c[2]
        else
        e = $hardrpg_state_epoch
        list = add_fo_by_condition(base)
        @hardrpg_fo_cache = [e, base, list] if e == $hardrpg_state_epoch
        end
        @hardrpg_feature_memo = list if memo
        list.dup
        end
        end
      RUBY
      Game_Actor.class_eval(text, '(note formula speedup)', 1)
      Game_Enemy.class_eval(text, '(note formula speedup)', 1)
      StateEpoch.install
      Game_BattlerBase.prepend(FeatureMemo)
      Game_Actor.prepend(ActorFeatureMemo)
      true
    end

    def same_list?(a, b)
      return false unless a.size == b.size
      i = 0
      n = a.size
      while i < n
        return false unless a[i].equal?(b[i])
        i += 1
      end
      true
    end

    # The section of the method's definition when it is the scripts' text. A wrapper (feature_objects)
    # only needs its own text to match: the methods it wraps stay as the game has them.
    def check(defs, key, stock = STOCK[key], wrapper = false)
      list = defs[key]
      return nil if list.empty?
      return nil unless wrapper ? list.last[0] == stock : list.all? { |t, _| t == stock }
      list.last[1]
    end

    # The method in use must be the one the matched section defined (no later rewrite or alias).
    def current?(cname, name, section)
      um = Object.const_get(cname).instance_method(name)
      loc = um.source_location
      loc && loc[0] == format('{%04d}', section)
    rescue StandardError
      false
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false
      return @status = 'off (not VX Ace)' unless Kernel.respond_to?(:rgss_main, true)
      return @status = 'off (no native events)' unless defined?(HardRPGNative::Norm)
      return @status = 'off (no battlers)' unless defined?(Game_BattlerBase) && defined?(Game_Battler)
      found = HardRPGVXAceScanCache.fetch(:hoshigata_formulas_v5) do
        defs = HardRPGRefreshFilter.definitions($RGSS_SCRIPTS || [], %w[Game_BattlerBase Game_Battler Game_Actor Game_Enemy RPG])
        keys = STOCK.keys.map { |key| [key, check(defs, key, STOCK[key], key.end_with?('#feature_objects'))] }
        keys << ['Game_Enemy#feature_objects', check(defs, 'Game_Enemy#feature_objects', STOCK['Game_Actor#feature_objects'], true)]
        %w[ex_p_data ex_r_data].each do |name|
          list = defs["RPG##{name}"]
          ok = list.size == 1 && list[0][0].start_with?("def #{name}\nreturn @#{name} if @#{name} != nil\n")
          keys << ["RPG::BaseItem##{name}", ok ? list[0][1] : nil]
        end
        keys.to_h
      end
      out = []
      if (section = found['Game_BattlerBase#ppf_param_plus']) && current?('Game_BattlerBase', :ppf_param_plus, section)
        # Defined from text inside the class, so an in-place eval finds constants as the original did.
        Game_BattlerBase.class_eval(STOCK['Game_BattlerBase#ppf_param_plus']
          .gsub(/eval\((f\.ex_[pr]_data\[[^\]]+\]\[param_id\]|text)\)/) { "HardRPGNoteEval.value(self, Game_BattlerBase, #{$1}) { |hardrpg_formula| eval(hardrpg_formula) }" } + "\nend",
          '(note formula speedup)', 1)
        out << 'stat bonus'
        # Their notes are read with `return @ex_p_data if @ex_p_data != nil`: != on a Hash runs a
        # Hash comparison on every stat read (7% of a battle). The same test with nil?.
        readers = %w[ex_p_data ex_r_data].select do |name|
          (sec = found["RPG::BaseItem##{name}"]) && current?('RPG::BaseItem', name.to_sym, sec)
        end
        unless readers.empty?
          RPG::BaseItem.prepend(Module.new do
            readers.each do |name|
              module_eval("def #{name}\n(v = @#{name}).nil? ? super : v\nend", '(note formula speedup)', 1)
            end
          end)
          out << 'note readers'
        end
      end
      if (section = found['Game_Battler#add_fo_by_condition']) && current?('Game_Battler', :add_fo_by_condition, section)
        Game_Battler.class_eval(STOCK['Game_Battler#add_fo_by_condition']
          .sub('eval(a[1])', 'HardRPGNoteEval.value(self, Game_Battler, a[1]) { |hardrpg_formula| eval(hardrpg_formula) }') + "\nend",
          '(note formula speedup)', 1)
        out << 'conditional features'
      end
      if (section = found['Game_Actor#olextend_data_2']) && current?('Game_Actor', :olextend_data_2, section)
        Game_Actor.class_eval(STOCK['Game_Actor#olextend_data_2']
          .sub('eval(f.olv_extend)', 'HardRPGNoteEval.value(self, Game_Actor, f.olv_extend) { |hardrpg_formula| eval(hardrpg_formula) }') + "\nend",
          '(note formula speedup)', 1)
        out << 'level cap break'
      end
      if (section = found['Game_Battler#void_guard_check']) && current?('Game_Battler', :void_guard_check, section)
        Game_Battler.class_eval(STOCK['Game_Battler#void_guard_check']
          .gsub(/eval\(((?:f|s|item)\.(?:f|is)_void_guard_rate)\)/) { "((hardrpg_n = HardRPGNoteEval.number(#{$1})) ? hardrpg_n : eval(#{$1}))" } + "\nend",
          '(note formula speedup)', 1)
        out << 'void guard'
      end
      out << 'feature lists kept until something changes' if out.include?('conditional features') && install_feature_memo(found)
      @status = out.empty? ? 'off (none)' : "on (#{out.join(', ')})"
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# One stat read keeps the first conditional feature list it builds (see HardRPGNoteEval).
module HardRPGNoteEval
  # One feature list per call of these methods: they only read the battler (stat reads, the
  # equipment check run on every HP change, the skill checks of the command window).
  def self.feature_memo(names)
    Module.new do
      names.each do |name|
        define_method(name) do |*args|
          return super(*args) if @hardrpg_feature_memo
          @hardrpg_feature_memo = true
          begin
            super(*args)
          ensure
            @hardrpg_feature_memo = nil
            @hardrpg_feature_base = nil
          end
        end
      end
    end
  end
  FeatureMemo = feature_memo(%i[param xparam sparam equippable? usable?])

  # A counter bumped before and after every method that changes what a battler's conditional
  # features can depend on, and once per frame: a kept list is used only while it is unchanged.
  # Each class that defines one of these methods itself gets its own wrapper, so a subclass's
  # version is covered as a whole.
  module StateEpoch
    METHODS = {
      'Game_BattlerBase' => %i[hp= mp= tp= add_param clear_states erase_state clear_buffs refresh recover_all],
      'Game_Battler' => %i[add_state add_new_state remove_state clear_states die revive add_buff add_debuff
                           remove_buff erase_buff on_battle_start on_battle_end],
      'Game_Actor' => %i[setup change_equip force_change_equip trade_item_with_party discard_equip
                         release_unequippable_items refresh change_exp change_level level_up level_down
                         learn_skill forget_skill change_class add_param actor_preserve actor_reverse
                         add_partner remove_partner change_partner max_spirits= setup_spirit],
      'Game_Enemy' => %i[transform],
      'Game_Unit' => %i[on_battle_start on_battle_end],
      'Game_Party' => %i[gain_item add_actor remove_actor setup_starting_members add_field_state remove_field_state],
      'Game_Troop' => %i[setup],
      'Game_Variables' => %i[[]=],
      'Game_Switches' => %i[[]=],
      'Game_SelfSwitches' => %i[[]=],
      'Game_BaseItem' => %i[object= set_equip],
      'Game_Interpreter' => %i[execute_command]
    }.freeze

    def self.install
      return if @installed
      @installed = true
      $hardrpg_state_epoch = 0
      METHODS.each do |cname, names|
        cls = (Object.const_get(cname) rescue nil)
        next unless cls.is_a?(Class)
        hidden = cls.private_instance_methods(false)
        own = names.select { |n| cls.instance_methods(false).include?(n) || hidden.include?(n) }
        next if own.empty?
        cls.prepend(Module.new do
          own.each do |name|
            define_method(name) do |*args, &block|
              $hardrpg_state_epoch += 1
              begin
                super(*args, &block)
              ensure
                $hardrpg_state_epoch += 1
              end
            end
            private name if hidden.include?(name)
          end
        end)
      end
      return unless defined?(Graphics)
      Graphics.singleton_class.prepend(Module.new do
        def update(*args)
          $hardrpg_state_epoch += 1
          super
        end
      end)
    end
  end
  ActorFeatureMemo = feature_memo(%i[equip_slots])
end

# Battle animation files ahead of use. Stock VX Ace disposes an animation's
# images when it ends and loads them again on its next use; the first load of
# a sheet decodes up to 7 MB (100-400 ms on the Vita, N.P.C. Dreams), and the
# first play of its sound effects reads and decodes them too. Once an action
# is chosen (or a battle starts) its animation is known, so the engine's
# prefetch worker prepares those files on another core. The same goes for the
# files a troop event will load once it starts (see event_list). Nothing the
# game does changes: it loads the same files, they are only ready sooner.
module HardRPGBattlePrefetch
  @status = nil
  class << self
    attr_reader :status

    def animation(id, subject = nil, urgent = false)
      ids = if id.to_i >= 0 then [id]
            elsif subject.respond_to?(:actor?) && subject.actor? && subject.respond_to?(:atk_animation_id1)
              [subject.atk_animation_id1, subject.atk_animation_id2]
            else []
            end
      ids.each do |i|
        animation_assets(i).each do |kind, path|
          # A sheet the game's Cache holds needs no read: asking for it would only fill the
          # worker's 8 MB of waiting files and push out the ones still to load.
          next if kind == :image && cached_image?(path)
          System.prefetch_asset(kind, path, urgent)
        end
      end
    rescue StandardError
      nil
    end

    # Stock Cache keys a bitmap by its folder and file name, which is the path asked for here.
    def cached_image?(path)
      cache = defined?(Cache) && Cache.instance_variable_get(:@cache)
      return false unless cache.is_a?(Hash) && (b = cache[path])
      !(b.disposed? rescue true)
    end

    # The files an animation loads: its two sheets and the sound effects of its timings. Built
    # once per animation id ($data_animations does not change during play).
    def animation_assets(i)
      @anim_assets ||= {}
      list = @anim_assets[i]
      return list if list
      list = []
      a = i.to_i > 0 && $data_animations && $data_animations[i]
      if a
        [a.animation1_name, a.animation2_name].each do |n|
          list << [:image, "Graphics/Animations/#{n}"] unless n.to_s.empty?
        end
        (a.timings || []).each do |t|
          n = t.se && t.se.name
          list << [:sound, "Audio/SE/#{n}"] unless n.to_s.empty?
        end
        list.uniq!
      end
      @anim_assets[i] = list
    end

    def action(act)
      obj = act.item
      animation(obj.animation_id, act.subject, true) if obj.respond_to?(:animation_id)
    rescue StandardError
      nil
    end

    # What this actor may pick: the attack and every skill it has. Not only the usable ones:
    # checking each skill's cost and seals took longer than the requests (BLACK SOULS II: a
    # tenth of the script time of its slowest frames).
    def actor_choices(actor)
      return unless actor
      # Asked at most every 5 s per actor: a request waits up to 20 s for the game to take it.
      now = Graphics.frame_count
      seen = (@choices_at ||= {}.compare_by_identity)[actor]
      return if seen && now - seen < 300 && now >= seen
      @choices_at[actor] = now
      ids = [-1]
      actor.skills.each { |sk| ids << sk.animation_id if sk } if actor.respond_to?(:skills)
      ids.uniq!
      ids.each { |id| animation(id, actor) }
    rescue StandardError
      nil
    end

    # A troop event (a page, or a common event the troop runs) starts: the files its commands
    # will load are asked for now, urgent, so another core decodes them while the event shows its
    # first messages and effects. BLACK SOULS II's Grand Guignol changes phase this way: a new
    # battle back (up to 621 ms to decode on the game thread) and new battlers (seven at 100 ms
    # each in its last phase), 2-3 s after the page starts. A file the game's Cache holds is not
    # asked for, nor one asked for in the last 10 s.
    def event_list(list)
      return unless list.is_a?(Array) && !list.empty?
      assets = (@event_assets ||= {}.compare_by_identity)[list] ||= event_scan(list, {}, [])
      return if assets.empty?
      now = Graphics.frame_count
      sent = (@event_sent ||= {})
      # Urgent requests go to the front of the worker's queue: sent last to first, they are
      # prepared first to last.
      assets.reverse_each do |kind, path|
        t = sent[path]
        next if t && now - t < 600 && now >= t
        next if kind == :image && cached_image?(path)
        sent[path] = now
        System.prefetch_asset(kind, path, true)
      end
    rescue StandardError
      nil
    end

    EVENT_IMAGES_MAX = 24

    def event_scan(list, seen, out)
      list.each do |cmd|
        break if out.size >= EVENT_IMAGES_MAX
        next unless cmd.respond_to?(:code) && (prm = cmd.parameters).is_a?(Array)
        case cmd.code
        when 283 # Change Battle Back
          out << [:image, "Graphics/Battlebacks1/#{prm[0]}"] unless prm[0].to_s.empty?
          out << [:image, "Graphics/Battlebacks2/#{prm[1]}"] unless prm[1].to_s.empty?
        when 231 # Show Picture
          out << [:image, "Graphics/Pictures/#{prm[1]}"] unless prm[1].to_s.empty?
        when 336 # Enemy Transform
          e = $data_enemies && $data_enemies[prm[1].to_i]
          out << [:image, "Graphics/Battlers/#{e.battler_name}"] if e && !e.battler_name.to_s.empty?
        when 337 # Show Battle Animation
          out.concat(animation_assets(prm[1].to_i))
        when 339 # Force Action
          sk = $data_skills && $data_skills[prm[2].to_i]
          out.concat(animation_assets(sk.animation_id)) if sk && sk.animation_id.to_i > 0
        when 250 # Play SE
          n = prm[0].respond_to?(:name) && prm[0].name
          out << [:sound, "Audio/SE/#{n}"] unless n.to_s.empty?
        when 117 # Call Common Event
          id = prm[0].to_i
          ce = !seen[id] && $data_common_events && $data_common_events[id]
          if ce && ce.list.is_a?(Array)
            seen[id] = true
            event_scan(ce.list, seen, out)
          end
        end
      end
      out.uniq!
      # Images first, in the order the event uses them: an event's battlers and battle backs are
      # needed sooner than most of its sound effects (BLACK SOULS II's last phase transforms seven
      # enemies, one every 0.15 s, starting 0.2 s after its page starts).
      out.sort_by!.with_index { |(kind, _), i| [kind == :image ? 0 : 1, i] }
      out
    end

    # What the battle will show first: the party's attacks and the enemies' skills.
    def battle_start
      @choices_at = nil
      @event_sent = nil
      $game_party.battle_members.each { |m| animation(-1, m) }
      $game_troop.members.each do |e|
        e.enemy.actions.each { |act| sk = $data_skills[act.skill_id]; animation(sk.animation_id) if sk && sk.animation_id >= 0 }
      end
    rescue StandardError
      nil
    end

    def install
      return @status if @status
      unless System.respond_to?(:prefetch_asset) && defined?(Game_Action) && defined?(Scene_Battle) &&
             Game_Action.method_defined?(:set_skill) && Game_Action.method_defined?(:set_item)
        return @status = 'off'
      end
      Game_Action.prepend(Module.new do
        def set_skill(*args)
          r = super
          HardRPGBattlePrefetch.action(self)
          r
        end

        def set_item(*args)
          r = super
          HardRPGBattlePrefetch.action(self)
          r
        end
      end)
      if defined?(Game_Interpreter) && Game_Interpreter.method_defined?(:setup) && defined?(Game_Troop)
        Game_Interpreter.prepend(Module.new do
          def setup(list, *args)
            r = super
            if $game_party && $game_party.in_battle && $game_troop.respond_to?(:interpreter) &&
               $game_troop.interpreter.equal?(self)
              HardRPGBattlePrefetch.event_list(list)
            end
            r
          end
        end)
      end
      Scene_Battle.prepend(Module.new do
        def start(*args)
          HardRPGBattlePrefetch.battle_start
          super
        end

        def start_actor_command_selection(*args)
          r = super
          HardRPGBattlePrefetch.actor_choices(BattleManager.actor) if defined?(BattleManager)
          r
        end
      end)
      @status = 'on'
    end
  end
end

# Far off-screen character sprites. With the native Spriteset_Map#update_characters and
# Sprite_Character#update, a sprite that was drawn, and whose character now is, more than a whole
# screen away is not updated (it would draw nothing), unless it has an animation or a balloon. Off
# when a script changes a Sprite_Character method that could do more than pick its picture or place.
module HardRPGOffscreenSprites
  # Methods a game may change and keep this on: they only choose what a visible sprite shows.
  # dispose: an update never calls it. The second line: Victor Engine Basic Module / Character
  # Control's picture steps (pose sheets). The third/fourth lines: CanariAlternate Multilayer's
  # layer-splitting and viewport helpers.
  SAFE = %w[set_character_bitmap update_src_rect update_position move_animation update_bitmap
            graphic_changed? set_tile_bitmap tileset_bitmap note dispose
            update_character_info set_bitmap set_bitmap_name set_bitmap_position get_sign hue
            update_tile_src_rect update_junction_sprite reset_sprite_origin dispose_junction_sprites
            multi_viewport valid_x? valid_y? horz_divide_sprite left_divide_sprite right_divide_sprite
            set_junction_sprite get_junction_sprite get_animation_viewport temp_viewport
            start_animation update_animation].freeze
  # Known script texts of other methods that only copy the character's look onto the sprite,
  # or whose state the native park guards check.
  KNOWN = {
    # Hime's Character Sprite Zoom: original update_other, then zoom_x/zoom_y from the character.
    'update_other' => %w[2696220213:2716806441:118],
    # CanariAlternate Multilayer + Star Aura Effect (星潟)
    'initialize' => %w[3927437112:2930589648:167 1005275208:1823157544:118],
    'update' => %w[2439566330:1723218754:151 3250733755:3727629176:71],
    'start_balloon' => %w[2596273265:319625372:63],
  }.freeze
  # ...each over this default text.
  KNOWN_BASE = {
    'update_other' => '800444980:3104521863:169',
    'initialize' => '1672252953:2481858407:109',
    'update' => '3098554649:2917607848:107',
    'start_balloon' => '3846192872:4009776665:239',
  }.freeze
  # Galv's Character Animations wraps every sprite's update: the default update (native), then a step
  # that only touches the party's look and the sprite's own idle count. The native skip would leave
  # that step out too, so with it the parking is done here: a parked sprite runs only that step.
  GALV = {
    'Sprite_Character#initialize' => '3542108543:1438000385:101',
    'Sprite_Character#update' => '3279057407:1952534086:224',
  }.freeze

  @status = nil
  class << self
    attr_reader :status

    def check(defs, swapped)
      %w[Spriteset_Map#update_characters Sprite_Character#update].each do |key|
        return "off (#{key} not native)" unless swapped.include?(key)
      end
      check_scripts(defs)
    end

    # Defs the normalizer does not read (not indented one or two spaces or a tab under their class
    # line) are invisible to check_scripts. A def like that under `class Sprite_Character` keeps this
    # off, except in Hudell's Character Effects, whose effects the native skip checks for itself.
    def check_unreadable(scripts)
      shake = HardRPGSpriteScripts.sections(scripts)[:shake]
      guard = false
      scripts.each_with_index do |section, i|
        next unless section.is_a?(Array) && (text = section[3]).is_a?(String)
        next unless text.match?(/\bclass\s+(?:::)?Sprite_Character\b/)
        next unless unread_sprite_def?(text)
        return "off (unread Sprite_Character def in section #{i})" unless i == shake
        guard = true
      end
      guard ? 'on (hudell guard)' : 'on'
    end

    def unread_sprite_def?(text)
      klass = nil
      indent = ''
      text.each_line do |line|
        if (m = line.match(/\A([ \t]*)(?:class|module)\s+(?:::)?([\w:<]+)/))
          indent = m[1]
          klass = m[2]
        elsif klass == 'Sprite_Character' && (m = line.match(/\A([ \t]*)def\s/))
          inner = m[1]
          return true unless inner.start_with?(indent) && inner[indent.size..].match?(/\A( {1,2}|\t)\z/)
        end
      end
      false
    end

    def check_scripts(defs)
      defs.each do |key, list|
        cname, name = key.split('#', 2)
        next unless cname == 'Sprite_Character' && !SAFE.include?(name)
        next if list.size <= 1
        known = KNOWN[name] || []
        next if HardRPGKnownMethods.digest(list[0][0]) == KNOWN_BASE[name] &&
                list.drop(1).all? { |text, _| known.include?(HardRPGKnownMethods.digest(text)) }
        return "off (custom Sprite_Character##{name})"
      end
      'on'
    end

    # The character classes whose origin_x, origin_y and flash_duration are Hudell's own readers
    # (lines 62, 69 and 93 of its section): the parking check may read their variables directly.
    def hudell_direct_classes
      shake = HardRPGVXAceScanCache.fetch(:sprite_scripts) { HardRPGSpriteScripts.sections }[:shake]
      return [] unless shake
      %w[Game_Event Game_Player Game_Follower Game_Vehicle].select do |cname|
        Object.const_defined?(cname) &&
          [['origin_x', 62], ['origin_y', 69], ['flash_duration', 93]].all? do |name, line|
            HardRPGSpriteScripts.at?(shake, cname, name, line)
          end
      end.map { |cname| Object.const_get(cname) }
    rescue StandardError
      []
    end

    # Galv's update over the native default update: parking in Ruby (GalvPark). Its status does not
    # start with "on", so the native-skip users (steady sprites, Galv's shadow parking) stay off.
    def install_galv(swapped)
      return nil unless defined?(Chara_Anims) && Sprite_Character.method_defined?(:galv_charanim_update)
      return nil unless (Sprite_Character.instance_method(:update).source_location rescue nil)
      found = HardRPGVXAceScanCache.fetch(:offscreen_galv) do
        locs = HardRPGKnownMethods.locate(GALV)
        next nil unless locs
        defs = HardRPGRefreshFilter.definitions($RGSS_SCRIPTS || [], %w[Sprite_Character])
        defs = defs.to_h do |key, list|
          [key, list.reject { |text, _| GALV[key] && HardRPGKnownMethods.digest(text) == GALV[key] }]
        end
        status = check_scripts(defs)
        status = check_unreadable($RGSS_SCRIPTS || []) if status == 'on'
        status == 'on' ? locs : nil
      end
      return 'off (galv with other sprite scripts)' unless found && HardRPGKnownMethods.same?(found)
      inner = Sprite_Character.instance_method(:galv_charanim_update)
      uc = Spriteset_Map.instance_method(:update_characters)
      return 'off (galv over a script update)' unless inner.source_location.nil? && inner.original_name == :update &&
                                                     uc.source_location.nil? &&
                                                     %w[Spriteset_Map#update_characters Sprite_Character#update].all? { |k| swapped.include?(k) }
      Sprite_Character.prepend(GalvPark)
      'galv park (ruby)'
    end

    # The native rule (native-events.cpp parkedOffscreen): no animation or balloon running or waiting,
    # and both where the sprite was last drawn and where its character is now lie more than a whole
    # screen beyond the screen's edges.
    def parked?(spr)
      return false unless spr.instance_of?(Sprite_Character)
      c = spr.instance_variable_get(:@character)
      return false if c.nil? || spr.instance_variable_get(:@animation) || spr.instance_variable_get(:@balloon_sprite)
      return false if positive?(spr.instance_variable_get(:@balloon_duration))
      return false if positive?(c.animation_id) || positive?(c.balloon_id)
      w = Graphics.width
      h = Graphics.height
      far?(spr.x, spr.y, w, h) && far?(c.screen_x, c.screen_y, w, h)
    end

    def positive?(v) = (Integer === v || Float === v) && v > 0

    def far?(x, y, w, h)
      (Integer === x || Float === x) && (Integer === y || Float === y) &&
        (x < -w || x > 2 * w || y < -h || y > 2 * h)
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false
      return @status = 'off (not VX Ace)' unless Kernel.respond_to?(:rgss_main, true)
      return @status = 'off (no native events)' unless defined?(HardRPGNative) && HardRPGNative.respond_to?(:set_option)
      swapped = HardRPGNative.respond_to?(:swapped) ? HardRPGNative.swapped : []
      galv = install_galv(swapped)
      return @status = galv if galv
      %w[Spriteset_Map#update_characters Sprite_Character#update].each do |key|
        cname, name = key.split('#', 2)
        um = (Object.const_get(cname).instance_method(name) rescue nil)
        return @status = "off (#{key} replaced later)" unless um && um.source_location.nil?
      end
      %w[Spriteset_Map#update_characters Sprite_Character#update].each do |key|
        return @status = "off (#{key} not native)" unless swapped.include?(key)
      end
      minto_light = false
      if Object.const_defined?(:Sprite_Character) && Object.const_defined?(:Sprite_Base)
        sc = Object.const_get(:Sprite_Character)
        sb = Object.const_get(:Sprite_Base)
        sc.ancestors.each do |mod|
          break if mod.equal?(sb)
          next if mod.equal?(sc)
          next unless mod.instance_methods(false).include?(:update)
          if mod.name == 'Add_Light_Sprite' && swapped.include?('Add_Light_Sprite#update')
            minto_light = true
          else
            return @status = "off (included #{mod.name}#update)"
          end
        end
      end
      @status = HardRPGVXAceScanCache.fetch(:offscreen) do
        status = check_scripts(HardRPGRefreshFilter.definitions($RGSS_SCRIPTS || [], %w[Sprite_Character]))
        status == 'on' ? check_unreadable($RGSS_SCRIPTS || []) : status
      end
      if @status.start_with?('on')
        if @status.include?('hudell')
          HardRPGNative.set_option('park_guard_hudell', true)
          HardRPGNative.set_option('hudell_direct', hudell_direct_classes)
        end
        if HardRPGNative.respond_to?(:swapped_digest) &&
           HardRPGNative.swapped_digest('Sprite_Character#update') == '3250733755:3727629176:71'
          HardRPGNative.set_option('park_guard_aura', true)
        end
        HardRPGNative.set_option('park_guard_minto_light', true) if minto_light
        HardRPGNative.set_option('offscreen_skip', true)
      end
      @status
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# Galv's update with its default update left out while the sprite is parked (its text, checked at
# start, after the galv_charanim_update call).
module HardRPGOffscreenSprites
  module GalvPark
    def update
      return super unless HardRPGOffscreenSprites.parked?(self)
      return if $game_switches[Chara_Anims::ANIM_SWITCH]
      return move_anim if $game_player.moving?
      @idletime += 1
      idle_anim if @idletime == 5
      idle_event if @idletime == Chara_Anims::COMMON_EVENT_TIME
    end
  end
end

# Popular per-sprite scripts with native versions (binding/sprite-scripts.cpp). Each script is matched by
# its whole section text, and every method the native module replaces must still be that text's.
module HardRPGSpriteScripts
  # name => [bytes, crc32, adler32] of the script section
  SECTIONS = {
    shake: [3288, 2996714353, 807731552],   # Hudell's Character Effects 1.5
    frames: [13900, 3333268617, 3104299944], # Modern Algebra's Extra Movement Frames 1.0.1
    tall: [6602, 3926983123, 1963855639],    # Tall Sprite Fix (Neon Black)
    zoom: [7436, 2253961055, 4282459025],    # Hime's Character Sprite Zoom
  }.freeze
  # module => [[section, class, method, line], ...] that must resolve to that section and line
  NEEDS = {
    TallSprite: [[:tall, 'Sprite_Character', 'update_bitmap', 38], [:tall, 'Sprite_Character', 'update_position', 49],
                 [:tall, 'Sprite_Character', 'sprite_is_onscreen?', 69], [:tall, 'Sprite_Character', 'get_edge_corner_dis', 82],
                 [:tall, 'Sprite_Character', 'check_encompassed_area', 89], [:tall, 'Game_Event', 'large_sprite', 151]],
    ExtraFrames: [[:frames, 'Sprite_Character', 'update_src_rect', 257]],
    ShakeZoom: [[:zoom, 'Sprite_Character', 'update_other', 121],
                [:shake, 'Sprite_Character', 'th_character_sprite_zoom_update_other', 118],
                [:shake, 'Sprite_Character', 'update_flash', 127], [:shake, 'Sprite_Character', 'update_origin', 134],
                [:shake, 'Game_CharacterBase', 'origin_x', 62], [:shake, 'Game_CharacterBase', 'origin_y', 69]],
  }.freeze

  @status = nil
  class << self
    attr_reader :status

    # {name => section index} of the matching sections.
    def sections(scripts = $RGSS_SCRIPTS || [])
      by_size = SECTIONS.map { |name, (bytes, _, _)| [bytes, name] }.to_h
      found = {}
      scripts.each_with_index do |section, i|
        next unless section.is_a?(Array) && section[3].is_a?(String)
        name = by_size[section[3].bytesize]
        next unless name
        _, crc, adler = SECTIONS[name]
        found[name] = i if Zlib.crc32(section[3]) == crc && Zlib.adler32(section[3]) == adler
      end
      found
    end

    # Galv's Character Effects: Sprite_Shadow's per-frame methods, each its exact text (the section's
    # settings differ per game, so it is matched method by method).
    GALV = { 'Sprite_Shadow#update_position' => '641374800:322576569:92',
             'Sprite_Shadow#get_angle' => '371233615:1491301954:358',
             'Sprite_Shadow#update_facing' => '341681818:3950914137:118',
             'Sprite_Shadow#update_other' => '2782869051:2586846037:95' }.freeze

    # Sprite_Shadow#update is Galv's: the sprite steps, then the shadow's own (its lines compared).
    GALV_UPDATE = ['def update', 'super', 'update_bitmap', 'update_src_rect', 'update_position', 'update_other',
                   'update_facing', 'end'].freeze
    def galv_update?
      um = Sprite_Shadow.instance_method(:update)
      loc = um.owner.equal?(Sprite_Shadow) && um.source_location
      found = loc && HardRPGKnownMethods.section_of(loc[0])
      lines = found && found[1].lines[loc[1] - 1, GALV_UPDATE.size]
      !!lines && lines.map(&:strip) == GALV_UPDATE
    rescue StandardError
      false
    end

    def galv_shadow?
      return false unless defined?(Sprite_Shadow) && Sprite_Shadow < Sprite_Character &&
                          defined?(HardRPGNative::SpriteScripts::GalvShadow)
      HardRPGVXAceScanCache.fetch(:galv_shadow) { !HardRPGKnownMethods.locate(GALV).nil? }
    end

    CHARACTERS = %w[Game_Event Game_Player Game_Follower Game_Vehicle].freeze

    # Hime's zoom: Game_Character#update and update_zoom are the section's (lines 154 and 159) for
    # every character class, and the alias it calls exists.
    def zoom_update?(found)
      return false unless found[:zoom] && defined?(HardRPGNative::SpriteScripts::ZoomUpdate)
      at?(found[:zoom], 'Game_Character', 'update', 154) &&
        Game_Character.method_defined?(:th_character_sprite_zooming_update, true) &&
        CHARACTERS.all? do |c|
          !Object.const_defined?(c) || (Object.const_get(c).instance_method(:update_zoom).source_location ==
                                        Game_Character.instance_method(:update_zoom).source_location &&
                                        at?(found[:zoom], c, 'update_zoom', 159))
        end
    rescue StandardError
      false
    end

    # Sound Emitting Events: Game_Event#update is exactly this wrapper (its section's other code is
    # not read by the normalizer, so the method's own lines are compared).
    MADSEE = ['def update(*args)', 'madsee_updt_1ex0(*args) # Call original method',
              '@madsee_emitter.update if @madsee_emitter', 'end'].freeze
    def madsee_update?
      return false unless defined?(Game_Event) && defined?(HardRPGNative::SpriteScripts::MadseeUpdate)
      um = Game_Event.instance_method(:update)
      loc = um.owner.equal?(Game_Event) && um.source_location
      found = loc && HardRPGKnownMethods.section_of(loc[0])
      return false unless found && Game_Event.method_defined?(:madsee_updt_1ex0, true)
      lines = found[1].lines[loc[1] - 1, MADSEE.size]
      lines && lines.map(&:strip) == MADSEE
    rescue StandardError
      false
    end

    def at?(index, cname, name, line)
      um = (Object.const_get(cname).instance_method(name) rescue nil)
      loc = um && um.source_location
      found = loc && HardRPGKnownMethods.section_of(loc[0])
      found && found[0] == index && loc[1] == line
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_sprite_scripts == false
      return @status = 'off (no natives)' unless defined?(HardRPGNative::SpriteScripts) && defined?(Sprite_Character)
      found = HardRPGVXAceScanCache.fetch(:sprite_scripts) { sections }
      on = NEEDS.select do |mod, list|
        list.all? { |sec, cname, name, line| found[sec] && at?(found[sec], cname, name, line) }
      end.keys
      galv = galv_shadow?
      return @status = 'off (no known scripts)' if on.empty? && !galv && !zoom_update?(found) && !madsee_update?
      HardRPGNative::SpriteScripts.bind(Sprite_Character)
      on.each { |mod| Sprite_Character.prepend(HardRPGNative::SpriteScripts.const_get(mod)) }
      if galv
        Sprite_Shadow.prepend(HardRPGNative::SpriteScripts::GalvShadow)
        on << :GalvShadow
        if galv_update? && HardRPGOffscreenSprites.status.to_s.start_with?('on')
          Sprite_Shadow.prepend(HardRPGNative::SpriteScripts::GalvShadowPark)
          HardRPGNative.set_option('shadow_park', true)
          on << :GalvShadowPark
        end
      end
      if zoom_update?(found)
        Game_Character.prepend(HardRPGNative::SpriteScripts::ZoomUpdate)
        on << :ZoomUpdate
      end
      if madsee_update?
        Game_Event.prepend(HardRPGNative::SpriteScripts::MadseeUpdate)
        on << :MadseeUpdate
      end
      @status = "on (#{on.join(' ')})"
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# Unchanged character sprites (binding/native-events.cpp, option steady_skip). A sprite whose last
# update changed nothing, and nothing that update reads has changed since, is not updated again. That
# holds only while every method a no-change update runs reads nothing but the sprite, the character
# instance variables in CHAR_IVARS (plus the known scripts' own), the map's scroll position and tiles
# and the screen size. So each such method the game resolves now must be native, an attribute of
# those variables, the default text, or a method of a known sprite script whose native module is on.
module HardRPGSteadySprites
  CHAR_CLASSES = %w[Game_Event Game_Player Game_Follower].freeze
  CHAR_IVARS = %w[@real_x @real_y @x @y @priority_type @jump_peak @jump_count @tile_id @character_name
                  @character_index @pattern @direction @opacity @blend_type @bush_depth @transparent
                  @animation_id @balloon_id].freeze
  # Instance variables each known sprite script's methods read from the character.
  SECTION_IVARS = { shake: %w[@origin_x @origin_y @angle @flash_duration @flash_color],
                    zoom: %w[@zoom_x @zoom_y], tall: %w[@large_sprite], frames: [] }.freeze
  MODULE_SECTIONS = { 'TallSprite' => %i[tall], 'ExtraFrames' => %i[frames], 'ShakeZoom' => %i[shake zoom] }.freeze
  # What an update that changes nothing calls (the steps that run only on a change, such as
  # set_character_bitmap or start_balloon, change the sprite: such an update is never skipped).
  SPRITE_NAMES = %w[update update_bitmap graphic_changed? update_src_rect update_position move_animation
                    update_other update_balloon setup_new_effect animation? update_animation
                    sprite_is_onscreen? check_encompassed_area get_edge_corner_dis update_origin
                    hudell_update_other th_character_sprite_zoom_update_other cp_011214_update_bitmap
                    cp_073013_update_pos maemf_updtsrcrect_2kq5 ma_update_emf_src_rect ma_char_is_emf_sprite?
                    character x y z ox oy width height visible opacity src_rect bitmap viewport
                    x= y= z= ox= oy= visible= opacity= blend_type= bush_depth= zoom_x= zoom_y= angle=
                    is_a?].freeze
  CHAR_NAMES = %w[tile_id character_name character_index pattern direction opacity blend_type bush_depth
                  transparent animation_id balloon_id screen_x screen_y screen_z jump_height shift_y
                  object_character? real_x real_y x y origin_x origin_y angle flash_duration zoom_x zoom_y
                  large_sprite is_a?].freeze
  MAP_NAMES = %w[adjust_x adjust_y display_x display_y terrain_tag loop_horizontal? loop_vertical? valid?
                 layered_tiles tileset tile_id width height screen_tile_x screen_tile_y].freeze
  MAP_IVARS = %w[@display_x @display_y].freeze
  # Default texts HardRPGNative::STOCK does not list. (Tiles are read from the map's data and the
  # tileset's flags, which no script changes in place; the native side checks the objects.)
  EXTRA = {
    'Game_Map#terrain_tag' => '3380447795:4215092644:158',
    'Game_Map#valid?' => '4029894196:4133621796:60',
    'Game_Map#layered_tiles' => '3802473541:3432518973:65',
    'Game_Map#tileset' => '3363835930:610275068:39',
    'Game_Map#tile_id' => '367210931:1138232817:44',
  }.freeze
  STOCK_TAGS = ['', 'jp', 'en', 'sp1'].freeze

  @status = nil
  @locs = nil
  class << self
    attr_reader :status

    def stock?(key, text)
      digest = HardRPGKnownMethods.digest(text)
      return true if EXTRA[key] == digest
      stock = defined?(HardRPGNative::STOCK) ? HardRPGNative::STOCK : {}
      STOCK_TAGS.include?(stock["#{key}:#{digest}"])
    end

    # nil when klass#name may run in a skipped update, else why not.
    def refuse(klass, name, allowed, ivars, swapped, parsed)
      um = (klass.instance_method(name) rescue nil)
      return nil unless um # never called: it would raise
      owner = um.owner
      key = "#{owner.name}##{name}"
      loc = um.source_location
      unless loc
        # an alias keeps the name it was defined under (hudell_update_other: the native update_other)
        return nil if [Kernel, Object, BasicObject, Sprite].include?(owner) || swapped.include?(key) ||
                      swapped.include?("#{owner.name}##{um.original_name}")
        return nil if owner.name.to_s.start_with?('HardRPGNative::SpriteScripts::')
        return "native #{key}"
      end
      index, src = HardRPGKnownMethods.section_of(loc[0])
      return "#{key} outside the scripts" unless src
      return nil if allowed.include?(index)
      if RubyVM::InstructionSequence.of(um).nil? # attr_reader / attr_writer
        return nil if ivars.nil? || ivars.include?("@#{name.to_s.chomp('=')}")
        return "attribute #{key}"
      end
      text, line = (parsed[index] ||= HardRPGNative::Norm.methods(src))[key]
      return nil if text && line == loc[1] && stock?(key, text)
      "custom #{key}"
    end

    def check(found, modules)
      allowed = modules.flat_map { |m| MODULE_SECTIONS[m] || [] }.map { |sec| found[sec] }.compact
      ivars = CHAR_IVARS + modules.flat_map { |m| MODULE_SECTIONS[m] || [] }.flat_map { |sec| SECTION_IVARS[sec] }
      swapped = HardRPGNative.respond_to?(:swapped) ? HardRPGNative.swapped : []
      parsed = {}
      groups = [[Sprite_Character, SPRITE_NAMES, nil]] +
               CHAR_CLASSES.map { |c| [Object.const_get(c), CHAR_NAMES, ivars] } +
               [[Game_Map, MAP_NAMES, MAP_IVARS]]
      groups.each do |klass, names, iv|
        names.each do |name|
          why = refuse(klass, name, allowed, iv, swapped, parsed)
          return ["off (#{why})", nil] if why
        end
      end
      ['on', ivars]
    end

    # Where each checked method resolves now.
    def resolutions
      groups = [[Sprite_Character, SPRITE_NAMES]] + CHAR_CLASSES.map { |c| [Object.const_get(c), CHAR_NAMES] } +
               [[Game_Map, MAP_NAMES]]
      groups.flat_map do |klass, names|
        names.map do |n|
          um = (klass.instance_method(n) rescue nil)
          um && [um.owner, um.source_location]
        end
      end + [Sprite_Character.ancestors.size]
    end

    # Called by the native loop after any method definition: are the methods still the ones checked?
    def steady_ok?
      @locs && resolutions == @locs
    rescue StandardError
      false
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_steady_sprites == false
      return @status = 'off (no natives)' unless HardRPGNative.respond_to?(:steady_setup)
      off = HardRPGOffscreenSprites.status.to_s
      return @status = "off (offscreen #{off})" unless off.start_with?('on')
      sprite = HardRPGSpriteScripts.status.to_s
      modules = sprite.start_with?('on') ? sprite[/\((.*)\)/, 1].to_s.split : []
      return @status = 'off (hudell without its native)' if off.include?('hudell') && !modules.include?('ShakeZoom')
      return @status = 'off (no Game_Map)' unless defined?(Game_Map) && CHAR_CLASSES.all? { |c| Object.const_defined?(c) }
      found = HardRPGVXAceScanCache.fetch(:sprite_scripts) { HardRPGSpriteScripts.sections }
      status, ivars = HardRPGVXAceScanCache.fetch(:steady) { check(found, modules) }
      return @status = status unless status == 'on'
      @locs = resolutions
      HardRPGNative.steady_setup(CHAR_CLASSES.map { |c| Object.const_get(c) }, ivars)
      HardRPGNative.set_option('steady_skip', true)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# Database load with collection paused. DataManager.load_database reads files whose objects the game
# keeps; a collection during the load only marks them again and again (BLACK SOULS II: 4 s of its
# start with collection on). Stock VX Ace keeps almost everything it loads, so collection simply
# stays paused. A custom loader can also parse text into temporary objects (LonaRPG builds its NPC
# and item tables from text files), so for those collection stays paused only until the heap or
# malloc'd memory has grown by a budget since the last collection: each file the loader opens is a
# checkpoint that collects once past the budget and pauses again.
module HardRPGDatabaseLoad
  PAGE_BUDGET = 1536        # Ruby heap pages (16 KB each): 24 MB of new objects
  MALLOC_BUDGET = 24 << 20  # bytes malloc'd since the last collection (strings, arrays)

  # File reads and load_data are the checkpoints while a custom loader runs.
  module Checkpoint
    def open(...) = (HardRPGDatabaseLoad.checkpoint; super)
    def read(...) = (HardRPGDatabaseLoad.checkpoint; super)
    def binread(...) = (HardRPGDatabaseLoad.checkpoint; super)
    def readlines(...) = (HardRPGDatabaseLoad.checkpoint; super)
    def foreach(...) = (HardRPGDatabaseLoad.checkpoint; super)
  end
  module LoadDataCheckpoint
    private

    def load_data(...) = (HardRPGDatabaseLoad.checkpoint; super)
  end

  class << self
    def checkpoint
      return unless @budgeted
      return if GC.stat(:heap_allocated_pages) - @pages < PAGE_BUDGET &&
                GC.stat(:malloc_increase_bytes) < MALLOC_BUDGET
      GC.enable
      GC.start
      GC.disable
      @pages = GC.stat(:heap_allocated_pages)
      @collections += 1
    end

    def paused(budgeted)
      was_off = GC.disable
      # A game that already paused collection itself decides when it runs.
      if budgeted && !was_off
        @budgeted = true
        @pages = GC.stat(:heap_allocated_pages)
        @collections = 0
      end
      yield
    ensure
      if @budgeted
        @budgeted = false
        report("database load: #{@collections} budget collection(s)") if @collections > 0
      end
      GC.enable unless was_off
    end

    def report(line)
      if defined?(MKXP) && MKXP.respond_to?(:puts) then MKXP.puts(line)
      elsif defined?(System) && System.respond_to?(:puts) then System.puts(line)
      end
    rescue StandardError
      nil
    end
  end

  STOCK = {
    load_database: '2368556974:3003328761:110',
    load_normal_database: '1477784392:3720216057:734',
    load_battle_test_database: '1833122437:1882585765:726',
    check_player_location: '63569226:3245811084:103',
  }.freeze

  def self.stock?
    return false unless defined?(DataManager) && defined?(HardRPGNative::Norm)
    parsed = {}
    STOCK.all? do |name, digest|
      next false unless DataManager.respond_to?(name, true)
      method = DataManager.method(name)
      next false unless method.owner.equal?(DataManager.singleton_class)
      file, line = method.source_location
      section = HardRPGKnownMethods.section_of(file)
      next false unless section
      index, src = section
      text, source_line = (parsed[index] ||= HardRPGNative::Norm.methods(src))["DataManager.self##{name}"]
      source_line == line && text && HardRPGKnownMethods.digest(text) == digest
    end
  end

  def self.wrap
    return if @wrapped || $hardrpg_vxace_map_speedups == false
    return unless defined?(DataManager) && DataManager.respond_to?(:load_database, true)
    @wrapped = true
    budgeted = !stock?
    if budgeted
      IO.singleton_class.prepend(Checkpoint)
      Kernel.prepend(LoadDataCheckpoint)
    end
    DataManager.singleton_class.prepend(Module.new do
      define_method(:load_database) do |*args, &block|
        HardRPGDatabaseLoad.paused(budgeted) { super(*args, &block) }
      end
    end)
  end
end

# Known method texts. A speedup that relies on a method being the default (or a known script's) text
# checks that the method a class resolves now was defined by a section holding exactly that text.
module HardRPGKnownMethods
  class << self
    def digest(text)
      "#{Zlib.crc32(text)}:#{Zlib.adler32(text)}:#{text.bytesize}"
    end

    def section_of(file)
      index = file.to_s[/\A\{(\d+)\}\z/, 1] || file.to_s[/\A(\d+):/, 1]
      section = index && ($RGSS_SCRIPTS || [])[index.to_i]
      section.is_a?(Array) && section[3].is_a?(String) ? [index.to_i, section[3]] : nil
    end

    # {"Class#name" => [file, line]} when each method in want ({"Class#name" => digest or digests})
    # is now that text, or nil. Digests come from HardRPGNative::Norm, as in native_events.rb.
    def locate(want)
      parsed = {}
      out = {}
      want.each do |key, digests|
        cname, name = key.split('#', 2)
        return nil unless Object.const_defined?(cname)
        klass = Object.const_get(cname)
        um = (klass.instance_method(name) rescue nil)
        return nil unless um && um.owner.equal?(klass)
        if native?(key, um)
          # native_events.rb swapped this text for its native: the same method, in C.
          return nil unless Array(digests).include?(HardRPGNative.swapped_digest(key))
          out[key] = :native
          next
        end
        loc = um.source_location
        return nil unless loc
        index, src = section_of(loc[0])
        return nil unless src
        text, line = (parsed[index] ||= HardRPGNative::Norm.methods(src))[key]
        return nil unless text && line == loc[1] && Array(digests).include?(digest(text))
        out[key] = loc
      end
      out
    end

    # The methods found by locate are still the ones in place.
    def same?(locs)
      locs.all? do |key, loc|
        cname, name = key.split('#', 2)
        um = (Object.const_get(cname).instance_method(name) rescue nil)
        next false unless um
        loc == :native ? native?(key, um) && um.owner.equal?(Object.const_get(cname)) : um.source_location == loc
      end
    end

    # um is the native native_events.rb put in place of key's default text.
    def native?(key, um)
      um.source_location.nil? && defined?(HardRPGNative) && HardRPGNative.respond_to?(:swapped_digest) &&
        !HardRPGNative.swapped_digest(key).nil?
    end
  end
end

# Erased pictures in the first VX Ace release (the Japanese default scripts, which many Japanese and
# Korean games keep): Sprite_Picture#update_bitmap is `self.bitmap = Cache.picture(@picture.name)`,
# and for a picture number that was erased (name "") Cache.empty_bitmap makes a new 32x32 Bitmap.
# That happens every frame for every picture number the game has used. On the Vita each new
# bitmap is a new texture and a render-target clear: Cat in the Box keeps 10 such pictures, which
# cost 11 ms of a frame. Later releases set the bitmap to nil instead. Here an erased picture keeps
# the blank bitmap it was given until its name changes, and shows the same nothing. This is only
# on while Sprite_Picture and the Cache methods it uses are the default text, so no script of the
# game draws into or keeps those bitmaps.
module HardRPGPictureBlank
  KNOWN = {
    'Sprite_Picture#initialize' => '397751729:812260337:75',
    'Sprite_Picture#dispose' => '1132531100:1345261496:42',
    'Sprite_Picture#update' => '3030361284:1994596617:85',
    'Sprite_Picture#update_bitmap' => '1248283342:2702644709:60',
    'Sprite_Picture#update_origin' => '3528918399:17050158:129',
    'Sprite_Picture#update_position' => '2226266617:20389351:84',
    'Sprite_Picture#update_zoom' => '670775139:3418496695:91',
    'Sprite_Picture#update_other' => '3775195220:3626906750:143',
  }.freeze
  CACHE = {
    'picture' => '778842951:2392594748:70',
    'load_bitmap' => '2913352449:4211100012:208',
    'empty_bitmap' => '49718248:758910329:40',
  }.freeze

  @status = nil
  class << self
    attr_reader :status

    # Cache's singleton methods (HardRPGKnownMethods.locate reads instance methods).
    def cache_ok?
      parsed = {}
      CACHE.all? do |name, digest|
        um = (Cache.method(name).unbind rescue nil)
        loc = um && um.owner.equal?(Cache.singleton_class) && um.source_location
        index, src = loc && HardRPGKnownMethods.section_of(loc[0])
        next false unless src
        text, line = (parsed[index] ||= HardRPGNative::Norm.methods(src))["Cache.self##{name}"]
        text && line == loc[1] && HardRPGKnownMethods.digest(text) == digest
      end
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_picture_blank == false
      return @status = 'off (no script)' unless defined?(Sprite_Picture) && defined?(Cache) &&
                                                defined?(HardRPGNative::Norm)
      found = HardRPGVXAceScanCache.fetch(:picture_blank) do
        locs = HardRPGKnownMethods.locate(KNOWN)
        locs && cache_ok? ? locs : nil
      end
      return @status = 'off (other script)' unless found && HardRPGKnownMethods.same?(found) && cache_ok?
      Sprite_Picture.prepend(Keep)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end

  module Keep
    def update_bitmap
      blank = @hardrpg_blank
      return if blank && @picture.name.empty? && bitmap.equal?(blank) && !blank.disposed?
      super
      @hardrpg_blank = @picture.name.empty? ? bitmap : nil
    end
  end
end

# Enemy gauges of C Winter's ATB ("敵ＡＰゲージ描画", ATB.ver(:enemy_gauge, 1.61)). Every enemy gets four
# gauge sprites (HP, MP, TP, AP), and each one draws its 6-pixel bar into a bitmap the size of the
# screen. Each gauge redraw (every ATB tick and status refresh) clears and re-uploads that whole
# 640x480 bitmap, and each one is drawn every frame, shown or not: N.P.C. Dreams' Maruoris troop (six
# enemies) has 24 of them, 29 MB, and battles there ran at 25-45 fps. Here each gauge gets a bitmap
# the size of its bar (the area its draw ever touches, at the same origin), so the screen shows the
# same pixels. Its position, set from the enemy sprite every frame, is only set again when something
# it is computed from changed. Two variants: the stock script (BLACK SOULS II) and N.P.C. Dreams'
# edit with gentlawk's overlap fix. Only when every method of the gauge sprite is one of their texts.
module HardRPGEnemyGauge
  # Methods every known variant shares.
  COMMON = {
    'Sprite_Enemy_Gauge#clear' => '210676534:2280262123:27',
    'Sprite_Enemy_Gauge#refresh' => '2059531762:735255440:76',
    'Sprite_Enemy_Gauge#draw_gauge' => '2790292231:3527374850:376',
    'Sprite_Enemy_Gauge#gauge_data' => '2053967131:3508102825:298',
  }.freeze
  # Stock 1.61 (BLACK SOULS II): bar centred on the enemy.
  STOCK = COMMON.merge(
    'Sprite_Enemy_Gauge#initialize' => '4058670288:1798486292:518',
    'Sprite_Enemy_Gauge#update_rect' => '2911233945:3661904369:182'
  ).freeze
  # N.P.C. Dreams: 1.61 with a gauge_x note offset, and gentlawk's update_rect on top, which calls
  # this 1.61 one first (by its alias).
  GENTLAWK = COMMON.merge(
    'Sprite_Enemy_Gauge#initialize' => '398848513:1535886071:546',
    'Sprite_Enemy_Gauge#update_rect' => '900242070:2331719809:165'
  ).freeze
  GENTLAWK_BASE = '2165163426:2702784520:176'
  OWN = %i[clear draw_gauge gauge_data initialize refresh update_rect].freeze
  BAR_HEIGHT = 6

  @status = nil
  class << self
    attr_reader :status

    # [file, line] of the aliased 1.61 update_rect under gentlawk's when it is that text.
    def gentlawk_base
      um = (Sprite_Enemy_Gauge.instance_method(:gentlawk_atb_gauge_update_rect) rescue nil)
      loc = um && um.owner.equal?(Sprite_Enemy_Gauge) && um.source_location
      index, src = loc && HardRPGKnownMethods.section_of(loc[0])
      return nil unless src
      text, line = HardRPGNative::Norm.methods(src)['Sprite_Enemy_Gauge#update_rect']
      text && line == loc[1] && HardRPGKnownMethods.digest(text) == GENTLAWK_BASE ? loc : nil
    end

    def own_methods
      (Sprite_Enemy_Gauge.instance_methods(false) + Sprite_Enemy_Gauge.private_instance_methods(false)).sort
    end

    # [:stock or :gentlawk, locations, base location] for the variant in place, or nil.
    def find
      if (locs = HardRPGKnownMethods.locate(GENTLAWK)) && (base = gentlawk_base)
        [:gentlawk, locs, base]
      elsif (locs = HardRPGKnownMethods.locate(STOCK))
        [:stock, locs, nil]
      end
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_enemy_gauge == false
      return @status = 'off (no script)' unless defined?(Sprite_Enemy_Gauge) && defined?(HardRPGNative::Norm)
      found = HardRPGVXAceScanCache.fetch(:enemy_gauge_v2) { find }
      return @status = 'off (other script)' unless found && HardRPGKnownMethods.same?(found[1])
      kind = found[0]
      own = kind == :gentlawk ? (OWN + [:gentlawk_atb_gauge_update_rect]).sort : OWN.sort
      return @status = 'off (other script)' unless own_methods == own && (kind == :stock || gentlawk_base == found[2])
      Sprite_Enemy_Gauge.prepend(kind == :gentlawk ? GentlawkRect : StockRect)
      Sprite_Enemy_Gauge.prepend(Small)
      @status = "on (#{kind})"
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end

  module Small
    # draw_gauge fills (0, 0, @gauge_width, 6) and clear clears: nothing is drawn anywhere else.
    def initialize(*args)
      super
      full = bitmap
      return unless full && !full.disposed?
      w = [[@gauge_width.to_i, 1].max, full.width].min
      self.bitmap = Bitmap.new(w, [BAR_HEIGHT, full.height].min)
      full.dispose
    end
  end

  # The stock 1.61 update_rect, set only when something it is computed from changed (the enemy
  # sprite calls it every frame).
  module StockRect
    def update_rect(x, y, z)
      bz = @battler_sprite.z
      return if @hardrpg_rect_x == x && @hardrpg_rect_y == y && @hardrpg_rect_bz == bz
      self.x = x - @gauge_width / 2
      self.y = y - @gauge_high
      self.y += ATB::ENEMY_GAUGE_POS_DATA[@gauge_number]
      self.z = bz + (@front_flag ? 1 : -1)
      @hardrpg_rect_x = x; @hardrpg_rect_y = y; @hardrpg_rect_bz = bz
    end
  end

  # gentlawk's update_rect and the 1.61 one it calls first, as one: the same final x, y and z,
  # set only when something they are computed from changed (each enemy sprite calls it twice a frame).
  module GentlawkRect
    def update_rect(x, y, z)
      bs = @battler_sprite
      bz = bs.z
      zoom = bs.zoom_x
      return if @hardrpg_rect_x == x && @hardrpg_rect_y == y && @hardrpg_rect_bz == bz && @hardrpg_rect_zoom == zoom
      self.x = x - @gauge_x
      self.y = y - @gauge_high * zoom
      self.y += ATB::ENEMY_GAUGE_POS_DATA[@gauge_number]
      self.z = bz + (@front_flag ? 100 : -1)
      @hardrpg_rect_x = x; @hardrpg_rect_y = y; @hardrpg_rect_bz = bz; @hardrpg_rect_zoom = zoom
    end
  end
end

# One battle status redraw per frame. Battle scripts often call Window_BattleStatus#refresh (the
# default one: clear, draw every actor) many times before the screen next shows: N.P.C. Dreams' ATB
# redraws it once for every battler's turn end, up to 16 times in one frame, 250-350 ms of stat
# reads and text where the player sees only the last. Here refresh only marks the window; it is
# drawn once, either right before the next frame (or screen capture) or as soon as any code uses its
# contents (to draw more on it, read it or replace it), so every drawing still lands in the same
# order. Only when the window's refresh in place is the default text.
module HardRPGStatusRedraw
  KNOWN = { 'Window_BattleStatus#refresh' => '388198202:1143672765:41' }.freeze

  @status = nil
  @pending = []
  class << self
    attr_reader :status

    def mark(window)
      @pending << window
    end

    def flush
      return if @pending.empty?
      list = @pending
      @pending = []
      list.each { |w| w.hardrpg_redraw_now }
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_status_redraw == false
      return @status = 'off (no script)' unless defined?(Window_BattleStatus) && defined?(HardRPGNative::Norm)
      found = HardRPGVXAceScanCache.fetch(:status_redraw) { HardRPGKnownMethods.locate(KNOWN) }
      # contents must be the engine's own: the Lazy one below stands in front of it.
      own = (Window_BattleStatus.instance_method(:contents) rescue nil)
      return @status = 'off (other script)' unless found && HardRPGKnownMethods.same?(found) &&
                                                   own && own.source_location.nil?
      Window_BattleStatus.prepend(Lazy)
      Graphics.singleton_class.prepend(Before)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end

  module Lazy
    def refresh
      return super if @hardrpg_redrawing || disposed?
      unless @hardrpg_redraw
        @hardrpg_redraw = true
        HardRPGStatusRedraw.mark(self)
      end
      nil
    end

    def contents
      hardrpg_redraw_now if @hardrpg_redraw
      super
    end

    def hardrpg_redraw_now
      return unless @hardrpg_redraw
      @hardrpg_redraw = nil
      return if disposed?
      @hardrpg_redrawing = true
      begin
        refresh
      ensure
        @hardrpg_redrawing = nil
      end
    end
  end

  # Everything that shows or captures the screen.
  module Before
    %i[update freeze transition snap_to_bitmap fadeout fadein wait play_movie].each do |name|
      next unless Graphics.respond_to?(name)
      define_method(name) do |*args, &block|
        HardRPGStatusRedraw.flush
        super(*args, &block)
      end
    end
  end
end

# Stock Cache lookups. Sprite_Battler#update_bitmap asks Cache.battler for its picture on every
# frame (twice with an aura script), and windows ask Cache.system for the icon sheet on every icon:
# each call builds the path string and looks it up two or three times (BLACK SOULS II's Grand
# Guignol: 12% of the battle's Ruby time). Here a lookup that returned a bitmap gives that same
# bitmap again while it is not disposed and the cache has not changed since (same hash, same size,
# no Cache.clear); anything else takes the stock path. A hue-changed image is loaded 32-bit and
# changed in place instead of copied from a 16-bit one (see hue_changed_bitmap). Only when every
# Cache method involved is the stock text.
module HardRPGCacheLookup
  KNOWN = {
    'load_bitmap' => '2913352449:4211100012:208',
    'normal_bitmap' => '28167168:1859985948:95',
    'hue_changed_bitmap' => '221022862:410466596:161',
    'include?' => '2950460178:1994659022:60',
    'clear' => '1880939685:3085701437:50',
  }.freeze

  @status = nil
  class << self
    attr_reader :status

    def stock?
      parsed = {}
      KNOWN.all? do |name, digest|
        um = (Cache.method(name).unbind rescue nil)
        loc = um && um.owner.equal?(Cache.singleton_class) && um.source_location
        index, src = loc && HardRPGKnownMethods.section_of(loc[0])
        next false unless src
        text, line = (parsed[index] ||= HardRPGNative::Norm.methods(src))["Cache.self##{name}"]
        text && line == loc[1] && HardRPGKnownMethods.digest(text) == digest
      end
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_cache_lookup == false
      return @status = 'off (no script)' unless defined?(Cache) && defined?(HardRPGNative::Norm)
      return @status = 'off (other script)' unless stock?
      Cache.singleton_class.prepend(Fast)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end

  module Fast
    def load_bitmap(folder_name, filename, hue = 0)
      cache = @cache
      if cache && (fast = @hardrpg_fast) && @hardrpg_fast_of.equal?(cache) && @hardrpg_fast_size == cache.size &&
         (by = fast[folder_name]) && (hues = by[filename]) && (b = hues[hue]) && !b.disposed?
        return b
      end
      b = super
      cache = @cache
      unless filename.empty?
        unless @hardrpg_fast_of.equal?(cache) && @hardrpg_fast_size == cache.size
          @hardrpg_fast = {}
          @hardrpg_fast_of = cache
          @hardrpg_fast_size = cache.size
        end
        ((@hardrpg_fast[folder_name] ||= {})[filename] ||= {})[hue] = b
      end
      b
    end

    # A hue-changed sheet (animations, battlers) is the file loaded as an ordinary 32-bit image
    # and hue-changed in place. Stock clones the cached normal image first; that image is stored
    # as dithered 16-bit, so the copy decoded its file a second time to get exact pixels (BLACK
    # SOULS II: 130-416 ms per enemy skill animation, after the 50-580 ms of the first load).
    # The normal image is not cached on the way, as it is only loaded for the copy; one already
    # cached is still copied as before.
    def hue_changed_bitmap(path, hue)
      cache = @cache
      key = [path, hue]
      return super if !cache || include?(key) || include?(path) || !Bitmap.respond_to?(:__hardrpg_new32)
      b = Bitmap.__hardrpg_new32(path)
      b.hue_change(hue)
      cache[key] = b
    end

    def clear(*args)
      @hardrpg_fast = nil
      super
    end
  end
end

# Battler state checks done every frame in battle.
# - Default Game_BattlerBase#buff_icons walks all 8 buff levels to build an icon list, and status
#   windows and enemy status sprites ask for it every frame. With no buff or debuff the list is
#   empty, so that case answers [] at once.
# - Saba's enemy status sprite ("Sprite_EnemyStatus", BLACK SOULS II, N.P.C. Dreams) checks each
#   frame whether any enemy changed, comparing new states and buff_icons arrays with the last ones
#   drawn. With the default states and buff_icons those arrays follow the battler's state ids and
#   buff levels one to one, so those are compared instead, without building arrays. It still
#   redraws exactly when the game's own check would.
module HardRPGBattlerChecks
  BUFFS = {
    'Game_BattlerBase#buff_icons' => '2268734321:2347247924:116',
    'Game_BattlerBase#buff_icon_index' => '521985996:694895886:215',
  }.freeze
  SABA = {
    'Game_BattlerBase#states' => '3730567365:4013626153:51',
    'Sprite_EnemyStatus#no_change?' => '3062876326:1008963499:390',
    'Sprite_EnemyStatus#save_enemy_status' => '3846328979:1416724429:349',
  }.freeze
  NO_BUFFS = Array.new(8, 0).freeze

  @status = nil
  class << self
    attr_reader :status

    # Game_Actor and Game_Enemy use Game_BattlerBase's own method.
    def inherited?(names)
      %w[Game_Actor Game_Enemy].all? do |c|
        Object.const_defined?(c) &&
          names.all? { |n| (Object.const_get(c).instance_method(n).owner rescue nil).equal?(Game_BattlerBase) }
      end
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_battler_checks == false
      return @status = 'off (no script)' unless defined?(Game_BattlerBase) && defined?(HardRPGNative::Norm)
      buffs = HardRPGVXAceScanCache.fetch(:battler_buffs) { HardRPGKnownMethods.locate(BUFFS) }
      buffs = nil unless buffs && HardRPGKnownMethods.same?(buffs) && inherited?(%i[buff_icons buff_icon_index])
      saba = nil
      if buffs && defined?(Sprite_EnemyStatus)
        saba = HardRPGVXAceScanCache.fetch(:saba_enemy_status) { HardRPGKnownMethods.locate(SABA) }
        saba = nil unless saba && HardRPGKnownMethods.same?(saba) && inherited?(%i[states])
      end
      return @status = 'off (other script)' unless buffs
      Game_BattlerBase.include(Readers)
      Game_BattlerBase.prepend(Buffs)
      Sprite_EnemyStatus.prepend(SabaCheck) if saba
      @status = saba ? 'on (buffs, enemy status)' : 'on (buffs)'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end

  # Plain readers for the battler's state ids and buff levels (never changed through them).
  module Readers
    def hardrpg_state_ids
      @states
    end

    def hardrpg_buffs
      @buffs
    end
  end

  module Buffs
    def buff_icons
      @buffs == NO_BUFFS ? [] : super
    end
  end

  module SabaCheck
    def no_change?
      ids = @hardrpg_state_ids
      return super unless ids && @enemy_hps
      buffs = @hardrpg_buffs
      sprites = @enemy_sprites
      sprites.size.times do |i|
        enemy = sprites[i].battler
        return false unless @enemy_hps[i] == enemy.hp
        return false unless @enemy_mps[i] == enemy.mp
        return false unless @enemy_exists[i] == enemy.exist?
        return false unless ids[i] == enemy.hardrpg_state_ids
        return false unless buffs[i] == enemy.hardrpg_buffs
      end
      true
    end

    def save_enemy_status
      super
      @hardrpg_state_ids = @enemy_sprites.map { |s| s.battler.hardrpg_state_ids.dup }
      @hardrpg_buffs = @enemy_sprites.map { |s| s.battler.hardrpg_buffs.dup }
    end
  end
end

# Battle status faces (BLACK SOULS II's face script, ED::BTL_FACE_RECT_*): draw_battle_face draws a
# strip of the actor's face from Cache.face and then disposes that cached face, so every status
# redraw (each action and turn) loads and decodes the face file again: about 46 ms per actor on
# the Vita, the largest single cost of BLACK SOULS II's battle stalls. This draws the same strip
# and keeps the face in the cache, as every other face the game draws stays.
module HardRPGBattleFace
  KNOWN = { 'Window_Base#draw_battle_face' => '1712626770:2894228523:347' }.freeze
  KEPT = <<~'RUBY'
    def draw_battle_face(face_name, face_index, x, y, size = 96)
      bitmap = Cache.face(face_name)
      rect = Rect.new(0,0,0,0)
      rect.x = face_index % 4 * 96 + ED::BTL_FACE_RECT_X
      rect.y = face_index / 4 * 96 + ED::BTL_FACE_RECT_Y
      rect.width = ED::BTL_FACE_RECT_WIDTH
      rect.height = ED::BTL_FACE_RECT_HEIGHT
      self.contents.blt(x, y, bitmap, rect)
    end
  RUBY

  @status = nil
  class << self
    attr_reader :status

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_battle_face == false
      return @status = 'off (no script)' unless defined?(Window_Base) && defined?(ED) && defined?(HardRPGNative::Norm) &&
                                               Window_Base.method_defined?(:draw_battle_face)
      found = HardRPGVXAceScanCache.fetch(:battle_face) { HardRPGKnownMethods.locate(KNOWN) }
      return @status = 'off (other script)' unless found && HardRPGKnownMethods.same?(found)
      Window_Base.class_eval(KEPT, '(battle face kept)', 1)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# Item and skill lists. Stock refresh draws every row of the list, also the rows below the window's
# view: BLACK SOULS II's battle item list has 48 rows, which took 60 ms on the Vita each time it
# opened. Here refresh draws the rows in view, and a row that comes into view (scrolling, a taller
# window) is drawn just before it shows, by the class's own draw_item. A row drawn or cleared
# by anything else is not drawn again. Only for classes where refresh, draw_all_items, item_rect,
# draw_item and clear_item are not redefined below the stock text, so rows sit where stock puts them.
module HardRPGLazyRows
  LISTS = {
    'Window_ItemList' => { 'Window_ItemList#refresh' => '2471938205:2002916908:57' },
    'Window_SkillList' => { 'Window_SkillList#refresh' => '2471938205:2002916908:57' }
  }.freeze
  BASE = {
    'Window_Selectable#draw_all_items' => '3736093345:598873076:53',
    'Window_Selectable#item_rect' => '598328856:655638055:180',
    'Window_Selectable#clear_item' => '1308607122:2541098494:59'
  }.freeze
  OWN = %i[refresh draw_all_items item_rect draw_item clear_item].freeze

  @status = nil
  @ok = {}
  class << self
    attr_reader :status

    # klass draws its rows with the stock layout: no class or module between it and Rows
    # (re)defines one of OWN.
    def lazy?(klass)
      v = @ok[klass]
      return v unless v.nil?
      ok = false
      klass.ancestors.each do |a|
        if a.equal?(Rows)
          ok = true
          break
        end
        break if OWN.any? { |m| a.method_defined?(m, false) || a.private_method_defined?(m, false) }
      end
      @ok[klass] = ok
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_lazy_rows == false
      return @status = 'off (no script)' unless defined?(Window_Selectable) && defined?(HardRPGNative::Norm)
      base = HardRPGVXAceScanCache.fetch(:lazy_rows_base) { HardRPGKnownMethods.locate(BASE) }
      return @status = 'off (other script)' unless base && HardRPGKnownMethods.same?(base)
      on = []
      LISTS.each do |cname, want|
        next unless Object.const_defined?(cname)
        found = HardRPGVXAceScanCache.fetch(:"lazy_rows_#{cname}") { HardRPGKnownMethods.locate(want) }
        next unless found && HardRPGKnownMethods.same?(found)
        Object.const_get(cname).prepend(Rows)
        on << cname
      end
      @status = on.empty? ? 'off (other script)' : "on (#{on.join(' ')})"
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end

  module Rows
    def refresh
      return super unless HardRPGLazyRows.lazy?(self.class)
      make_item_list
      create_contents
      n = item_max
      @hardrpg_rows = Array.new(n, true)
      @hardrpg_rows_left = n
      @hardrpg_rows_view = nil
      hardrpg_draw_rows
    end

    def create_contents
      @hardrpg_rows = nil
      super
    end

    def draw_item(index, *rest)
      rows = @hardrpg_rows
      if rows && rows[index]
        rows[index] = nil
        @hardrpg_rows = nil if (@hardrpg_rows_left -= 1) <= 0
      end
      super
    end

    def clear_item(index)
      rows = @hardrpg_rows
      if rows && rows[index]
        rows[index] = nil
        @hardrpg_rows = nil if (@hardrpg_rows_left -= 1) <= 0
      end
      super
    end

    def oy=(value)
      super
      hardrpg_draw_rows if @hardrpg_rows
    end

    def height=(value)
      super
      hardrpg_draw_rows if @hardrpg_rows
    end

    def update
      hardrpg_draw_rows if @hardrpg_rows
      super
    end

    # Draws the rows not drawn yet that are in view, and the row after them.
    def hardrpg_draw_rows
      return if disposed?
      h = item_height
      return if h <= 0
      top = oy
      view = [top, height, padding, padding_bottom]
      return if view == @hardrpg_rows_view
      @hardrpg_rows_view = view
      first = top / h
      first = 0 if first < 0
      last = (top + height - padding - padding_bottom - 1) / h + 1
      cols = col_max
      i = first * cols
      stop = (last + 1) * cols
      while i < stop && (rows = @hardrpg_rows)
        draw_item(i) if rows[i]
        i += 1
      end
    end
  end
end

# Party usable checks. Item lists ask $game_party.usable? for every item the party holds (BLACK SOULS
# II's battle item list: 391, of them 262 weapons and armors), and stock asks each member, whose
# stock usable? is false for anything that is not an item or a skill. Here that answer comes
# without asking the members. Only while both methods are the stock text and Game_Actor keeps
# Game_BattlerBase's usable?.
module HardRPGPartyUsable
  KNOWN = {
    'Game_Party#usable?' => '3353755274:2922583584:61',
    'Game_BattlerBase#usable?' => '3758195069:83441076:150'
  }.freeze

  @status = nil
  class << self
    attr_reader :status

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_party_usable == false
      return @status = 'off (no script)' unless defined?(Game_Party) && defined?(Game_Actor) && defined?(RPG::Item) &&
                                               defined?(HardRPGNative::Norm)
      found = HardRPGVXAceScanCache.fetch(:party_usable) { HardRPGKnownMethods.locate(KNOWN) }
      return @status = 'off (other script)' unless found && HardRPGKnownMethods.same?(found) &&
                                                   Game_Actor.instance_method(:usable?).owner.equal?(Game_BattlerBase)
      Game_Party.prepend(Fast)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end

  module Fast
    def usable?(item)
      return false unless RPG::Item === item || RPG::Skill === item
      super
    end
  end
end

# Garbage collection after a save is loaded. Loading a save makes every object of the game state
# at once (BLACK SOULS II: about 350,000), all young. Ruby makes an object old after it lives
# through three collections, and until then each minor collection marks them all: the first two
# after a load took 450-500 ms each, one frame each, a few seconds into play. The load itself
# runs one; a minor and a full collection right after it make them old while the load screen
# is still up.
module HardRPGLoadGC
  @status = nil
  class << self
    attr_reader :status, :last_ms

    def collect
      t = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      GC.start(full_mark: false)
      # The last one full: Ruby sets its limit of old objects at a full collection, and with the
      # limit of before the load, the next allocations ran a full one at once (LISA: 50 ms, and
      # its sweep slowed the next frames).
      GC.start
      @last_ms = (Process.clock_gettime(Process::CLOCK_MONOTONIC) - t) * 1000
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_load_gc == false
      return @status = 'off (no DataManager)' unless defined?(DataManager) && DataManager.respond_to?(:load_game_without_rescue)
      DataManager.singleton_class.prepend(Hook)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end

  module Hook
    def load_game_without_rescue(*args)
      r = super
      HardRPGLoadGC.collect if r
      r
    end
  end
end

# Battle log. Stock Window_BattleLog#refresh clears the log and draws every line again, and it
# runs for each line added, replaced or taken back, so a turn's fourth line draws four lines of
# text (BLACK SOULS II: a third of its slowest battle frames' script time went to battle log
# text). Here the lines equal to the ones already drawn stay, and the log is cleared and drawn
# from the first changed line down, by the class's own draw_line. A line that could draw
# differently now (an escape code that reads the game's state: \V, \N, \P, \G, or one of another
# script) is drawn again with everything below it. Anything else that touches the log's
# contents, or a new contents bitmap, makes the next refresh a full one. Only while refresh,
# draw_line and draw_background are known texts and contents is the engine's own.
module HardRPGBattleLog
  KNOWN = {
    'Window_BattleLog#refresh' => '3897672445:3364494825:80',
    'Window_BattleLog#draw_background' => '1108671835:928980812:84'
  }.freeze
  STOCK_LINE = '3910685501:2704946312:141'
  # EnDlEss DREamER's damage popup (BLACK SOULS II): draws one centred line in its FF message
  # mode, else calls the draw_line it replaced (ed_damage_popup_draw_line), which must be stock.
  ED_LINE = '1122367903:3233834767:289'
  # Escape codes that draw the same whenever they are drawn: colour, icon, font size.
  STATIC = /\\(?:[CI]\[\d+\]|[{}])/i

  @status = nil
  class << self
    attr_reader :status

    def steady?(line)
      !line.include?('\\') || !line.gsub(STATIC, '').include?('\\')
    end

    # Where draw_line is a known text: stock, or the damage popup's with stock beneath it.
    def draw_line_found
      key = 'Window_BattleLog#draw_line'
      stock = HardRPGKnownMethods.locate(key => STOCK_LINE)
      return stock if stock
      ed = HardRPGKnownMethods.locate(key => ED_LINE)
      return nil unless ed && Window_BattleLog.method_defined?(:ed_damage_popup_draw_line)
      loc = Window_BattleLog.instance_method(:ed_damage_popup_draw_line).source_location
      index, src = loc && HardRPGKnownMethods.section_of(loc[0])
      text, at = src && HardRPGNative::Norm.methods(src)[key]
      return nil unless text && at == loc[1] && HardRPGKnownMethods.digest(text) == STOCK_LINE
      ed
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_battle_log == false
      return @status = 'off (no script)' unless defined?(Window_BattleLog) && defined?(HardRPGNative::Norm)
      found = HardRPGVXAceScanCache.fetch(:battle_log_v2) { HardRPGKnownMethods.locate(KNOWN) }
      line = HardRPGVXAceScanCache.fetch(:battle_log_line) { draw_line_found }
      own = (Window_BattleLog.instance_method(:contents) rescue nil)
      return @status = 'off (other script)' unless found && HardRPGKnownMethods.same?(found) &&
                                                   line && HardRPGKnownMethods.same?(line) &&
                                                   own && own.source_location.nil?
      Window_BattleLog.prepend(Kept)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end

  module Kept
    def refresh
      lines = @lines
      drawn = @hardrpg_log_drawn
      unless drawn && !@hardrpg_log_touched && lines.is_a?(Array) && !disposed?
        @hardrpg_log_drawing = true
        begin
          result = super
        ensure
          @hardrpg_log_drawing = nil
        end
        hardrpg_log_note(@lines)
        return result
      end
      k = 0
      n = drawn.size < lines.size ? drawn.size : lines.size
      while k < n
        l = lines[k]
        break unless l.is_a?(String) && drawn[k] == l && HardRPGBattleLog.steady?(l)
        k += 1
      end
      @hardrpg_log_drawing = true
      begin
        draw_background
        c = contents
        y = k == 0 ? 0 : item_rect(k).y
        if y <= 0
          c.clear
        elsif y < c.height
          c.clear_rect(0, y, c.width, c.height - y)
        end
        i = k
        while i < lines.size
          draw_line(i)
          i += 1
        end
      ensure
        @hardrpg_log_drawing = nil
      end
      hardrpg_log_note(lines)
    end

    def hardrpg_log_note(lines)
      @hardrpg_log_touched = nil
      @hardrpg_log_drawn = lines.is_a?(Array) ? lines.map { |l| l.is_a?(String) ? (l.frozen? ? l : l.dup) : nil } : nil
      nil
    end

    def contents
      @hardrpg_log_touched = true unless @hardrpg_log_drawing
      super
    end

    def contents=(bitmap)
      @hardrpg_log_drawn = nil
      super
    end
  end
end

# Item and state objects, asked for by every feature list build (equipment and states).
# - Default Game_BaseItem#object asks is_skill?, is_item?, is_weapon? and is_armor? in turn, each a
#   method call comparing @class; this compares @class itself, in the same order.
# - Default Game_BattlerBase#states looks up each state id in a block; values_at does the same
#   lookups in one call.
module HardRPGObjects
  # The default class checks and object are one block of text: is_skill? at its first line.
  BASE_ITEM = { 'Game_BaseItem#is_skill?' => '1801954515:2562950938:389' }.freeze
  # Lines of the others after is_skill?'s line, in the default text.
  BASE_ITEM_LINES = { is_item?: 1, is_weapon?: 2, is_armor?: 3, object: 8 }.freeze
  STATES = { 'Game_BattlerBase#states' => '3730567365:4013626153:51' }.freeze

  @status = nil
  class << self
    attr_reader :status

    def base_item_ok?
      return false unless defined?(Game_BaseItem)
      found = HardRPGVXAceScanCache.fetch(:base_item_object) { HardRPGKnownMethods.locate(BASE_ITEM) }
      return false unless found && HardRPGKnownMethods.same?(found)
      file, line = found['Game_BaseItem#is_skill?']
      BASE_ITEM_LINES.all? do |name, off|
        um = (Game_BaseItem.instance_method(name) rescue nil)
        um && um.owner.equal?(Game_BaseItem) && um.source_location == [file, line + off]
      end
    end

    def states_ok?
      found = HardRPGVXAceScanCache.fetch(:battler_states) { HardRPGKnownMethods.locate(STATES) }
      found && HardRPGKnownMethods.same?(found) && HardRPGBattlerChecks.inherited?(%i[states])
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_objects == false
      return @status = 'off (no script)' unless defined?(Game_BattlerBase) && defined?(HardRPGNative::Norm)
      on = []
      if base_item_ok?
        Game_BaseItem.prepend(BaseItem)
        on << 'items'
      end
      if states_ok?
        Game_BattlerBase.prepend(States)
        on << 'states'
      end
      @status = on.empty? ? 'off (other script)' : "on (#{on.join(', ')})"
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end

  module BaseItem
    def object
      c = @class
      return $data_skills[@item_id]  if c == RPG::Skill
      return $data_items[@item_id]   if c == RPG::Item
      return $data_weapons[@item_id] if c == RPG::Weapon
      return $data_armors[@item_id]  if c == RPG::Armor
      return nil
    end
  end

  module States
    def states
      ids = @states
      ids.empty? ? [] : $data_states.values_at(*ids)
    end
  end
end

# Feature lists. Every stat, rate and skill check of the default scripts asks features(code) or
# features_with_id(code, id), which join the features of every feature object (actor, class,
# equipment, states) into a new list and then filter it: in battle that is thousands of lists a
# second (BLACK SOULS II: a quarter of the script time in its slowest frames). The joined and
# filtered lists are kept per battler and used again while feature_objects gives the same
# objects in the same order, each with the same features list of the same length; anything else
# builds them again as the default scripts do. Callers get their own copy each time. The lists
# live in a table beside the battlers, never on them, so saves stay as they were.
# Asking feature_objects itself (states, equipment, class) was then most of the cost, so while no
# method that changes a battler, the party, a variable or a switch ran since (the counter of
# HardRPGNoteEval::StateEpoch, bumped once per frame too) and the state ids are the same, the
# lists are used without asking it.
module HardRPGFeatureLists
  KNOWN = {
    'Game_BattlerBase#all_features' => '2910537604:3496876584:72',
    'Game_BattlerBase#features' => '1218573097:3503036012:62',
    'Game_BattlerBase#features_with_id' => '3659186264:1430986925:94',
  }.freeze

  KEPT = ObjectSpace::WeakMap.new

  @status = nil
  class << self
    attr_reader :status

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_feature_lists == false
      return @status = 'off (no script)' unless defined?(Game_BattlerBase) && defined?(HardRPGNative::Norm)
      found = HardRPGVXAceScanCache.fetch(:feature_lists) { HardRPGKnownMethods.locate(KNOWN) }
      return @status = 'off (other script)' unless found && HardRPGKnownMethods.same?(found) &&
                                                   HardRPGBattlerChecks.inherited?(%i[all_features features features_with_id])
      HardRPGNoteEval::StateEpoch.install
      Game_BattlerBase.prepend(Kept)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end

  module Kept
    # [objects, their features lists, those lists' sizes, joined list, by code, by code and id,
    #  counter when last checked, state ids then]
    def hardrpg_feature_lists
      k = KEPT[self]
      e = $hardrpg_state_epoch
      return k if k && e && k[6] == e && k[7] == @states
      fo = feature_objects
      fresh = e && e == $hardrpg_state_epoch
      if k && fo.is_a?(Array)
        objs = k[0]
        n = fo.size
        if objs.size == n
          lists = k[1]
          sizes = k[2]
          i = 0
          while i < n
            o = fo[i]
            break unless o.equal?(objs[i])
            f = o.features
            break unless f.equal?(lists[i]) && f.size == sizes[i]
            i += 1
          end
          if i == n
            k[6] = fresh ? e : nil
            k[7] = @states.dup if fresh && k[7] != @states
            return k
          end
        end
      end
      lists = fo.map(&:features)
      KEPT[self] = [fo.dup, lists, lists.map(&:size), fo.inject([]) { |r, obj| r + obj.features }, {}, {},
                    fresh ? e : nil, fresh && @states ? @states.dup : nil]
    end

    def all_features
      hardrpg_feature_lists[3].dup
    end

    def features(code)
      k = hardrpg_feature_lists
      (k[4][code] ||= k[3].select { |ft| ft.code == code }).dup
    end

    def features_with_id(code, id)
      k = hardrpg_feature_lists
      ((k[5][code] ||= {})[id] ||= k[3].select { |ft| ft.code == code && ft.data_id == id }).dup
    end
  end
end

# tomoaky's battle scripts (BLACK SOULS II, N.P.C. Dreams and other Japanese VX Ace games), run
# for every battler or mist sprite each frame:
# - "RGSS3_オーラエフェクト" (aura effect) asks state? once per aura state (11 in BLACK SOULS II)
#   for each battler, every frame. With the default state? that is "does the battler have any
#   of these state ids", answered with one array intersection, or at once with no states.
# - "RGSS3_バトルミスト" (battle mist) reads each mist sprite's z five times and the screen width
#   twice per frame; this reads them once. Same positions, zoom and opacity.
module HardRPGTomoaky
  AURA = {
    'Sprite_Battler#update' => '1487670739:577679075:522',
    'Game_BattlerBase#state?' => '3352548967:2587037979:47',
  }.freeze
  MIST = {
    'Sprite_Mist#update' => '1329888449:4143584879:68',
    'Sprite_Mist#update_position' => '2974965381:2244888124:235',
  }.freeze

  AURA_UPDATE = <<~'RUBY'
    def update
      tmaura_sprite_battler_update
      if @battler
        if @use_sprite
          @aura_sprite.x = self.x
          @aura_sprite.y = self.y - (self.bitmap.height * self.zoom_y).round / 2
          @aura_sprite.z = self.z - 1
          @aura_sprite.mirror = self.mirror
          @aura_sprite.opacity = 0
          ids = @battler.hardrpg_state_ids
          unless ids.empty? || (ids & TMAURA::AURA_STATE).empty?
            @aura_sprite.opacity = self.opacity * 3 / 4
            @aura_count = (@aura_count + 1) % 180
            f = Math.sin(Math::PI * @aura_count / 90) * 0.05 + self.zoom_x * 1.1
            @aura_sprite.zoom_x = @aura_sprite.zoom_y = f
          end
        end
      end
    end
  RUBY

  MIST_UPDATE = <<~'RUBY'
    def update_position
      z = self.z
      base = @base_x
      self.x = (base - (Graphics.width / 2)) * z / 128 + base
      self.y = z / 4 + 160
      self.zoom_x = z * 0.003 + 0.25
      self.zoom_y = self.zoom_x
      self.opacity = (z >= 536 ? (600 - z) * 4 : z)
    end

    def update
      super
      z = self.z + 1
      self.z = z
      z >= 600 ? setup : update_position
    end
  RUBY

  @status = nil
  class << self
    attr_reader :status

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_tomoaky == false
      return @status = 'off (no script)' unless defined?(HardRPGNative::Norm) && defined?(Game_BattlerBase) &&
                                               (defined?(TMAURA) || defined?(TMBMIST))
      on = []
      if defined?(TMAURA) && defined?(Sprite_Battler) &&
         (Sprite_Battler.method_defined?(:tmaura_sprite_battler_update) ||
          Sprite_Battler.private_method_defined?(:tmaura_sprite_battler_update))
        aura = HardRPGVXAceScanCache.fetch(:tomoaky_aura) { HardRPGKnownMethods.locate(AURA) }
        if aura && HardRPGKnownMethods.same?(aura) && HardRPGBattlerChecks.inherited?(%i[state?]) &&
           TMAURA::AURA_STATE.is_a?(Array)
          Game_BattlerBase.include(HardRPGBattlerChecks::Readers)
          Sprite_Battler.class_eval(AURA_UPDATE, '(tomoaky aura)', 1)
          on << 'aura'
        end
      end
      if defined?(Sprite_Mist)
        mist = HardRPGVXAceScanCache.fetch(:tomoaky_mist) { HardRPGKnownMethods.locate(MIST) }
        if mist && HardRPGKnownMethods.same?(mist)
          Sprite_Mist.class_eval(MIST_UPDATE, '(tomoaky mist)', 1)
          on << 'mist'
        end
      end
      @status = on.empty? ? 'off (other script)' : "on (#{on.join(', ')})"
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# Jet10985's pathfinder with Venima's changes ("Pathfinding & Event formations"), used by many VX
# Ace games for chasers: every step of a chase runs a whole search from the chaser to the player.
# Its open and closed lists are arrays searched one node at a time, so a search that gives up after
# 1000 nodes made millions of Ruby calls (Ao Oni's Mines: 0.65 s). This is the same search with
# hash lookups: the same nodes in the same order, the same passable? calls, the same route (built
# by the game's own recreate_path). Jet's plain version with only the distance change (no jump
# argument, Cat in the Box) is the same text without jump, and gets the same search. While a search runs, the map also answers events_xy_nt from a
# position index and keeps each tile's passage answer; nothing on the map moves during a search.
module HardRPGJetPath
  SEARCH = {
    # Venima's text, then the same text without its jump argument.
    'Game_Map#find_path' => %w[2400997801:1770213618:981 2262987289:3909045474:969],
    'Game_Map#each_neighbor' => '2944310640:2801426332:285',
    'Node#initialize' => '125828196:1832460518:97',
    'Node#mark_path' => '20748930:1743394057:58',
    'Node#total_cost' => '2998039965:4148432274:36',
    'Node#==' => '1777592114:3266513829:34',
    'Point#initialize' => '1722425002:3386641041:34',
    'Point#==' => '2464398210:1049369115:80',
    'Point#distance' => '1806895824:1164841673:59',
    'Game_Map#round_x' => '3717177633:1181881102:57',
    'Game_Map#round_y' => '2321096418:1017254612:57',
    'Game_Map#round_x_with_direction' => '3260917369:3740472808:76',
    'Game_Map#round_y_with_direction' => '3040158680:3749320172:76',
  }.freeze
  # The event index stands in for the default events_xy_nt (default pos_nt? and pos?).
  INDEX = {
    'Game_Map#events_xy_nt' => '2271787243:574692209:75',
    'Game_CharacterBase#pos_nt?' => '1977972506:296422599:41',
    'Game_CharacterBase#pos?' => '1023083197:2722236635:33',
  }.freeze
  # A tile's passage depends only on the map's tiles and its tile events.
  MEMO = {
    'Game_Map#passable?' => '516777856:3980661519:69',
    'Game_Map#check_passage' => '973991880:1095123498:199',
    'Game_Map#all_tiles' => '2025312439:2612010914:89',
    'Game_Map#layered_tiles' => '3802473541:3432518973:65',
    'Game_Map#tile_id' => '367210931:1138232817:44',
    'Game_Map#tile_events_xy' => '937110794:678566796:75',
    'Game_Map#tileset' => '3363835930:610275068:39',
  }.freeze
  # Node#<=> is an operator method the normalizer does not read: its three lines, checked directly.
  COMPARE = ['def <=>(other)', 'total_cost <=> other.total_cost', 'end'].freeze
  W = 1 << 16 # node key: x * W + y, for map coordinates

  @status = nil
  @mode = 7 # 1: search, 2: event index, 4: passage memo (tests switch them)
  class << self
    attr_reader :status, :pos_ok
    attr_accessor :mode

    def compare_ok?
      um = (Node.instance_method(:<=>) rescue nil)
      loc = um && um.owner.equal?(Node) && um.source_location
      _, src = loc && HardRPGKnownMethods.section_of(loc[0])
      return false unless src
      lines = src.lines[loc[1] - 1, 3] || []
      lines.map { |l| HardRPGNative::Norm.norm_line(l.chomp) } == COMPARE
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_jet_path == false
      return @status = 'off (no script)' unless defined?(Jet::Pathfinder) && defined?(Node) && defined?(Point) &&
                                                defined?(Game_Map) && defined?(HardRPGNative::Norm)
      found = HardRPGVXAceScanCache.fetch(:jet_path) do
        search = HardRPGKnownMethods.locate(SEARCH)
        search && compare_ok? ? [search, HardRPGKnownMethods.locate(INDEX), HardRPGKnownMethods.locate(MEMO)] : nil
      end
      return @status = 'off (other script)' unless found && HardRPGKnownMethods.same?(found[0])
      # The native events_xy_nt and passable? chain answer faster than the index and memo in front
      # of them would (a Ruby method in front would also send every native call through Ruby).
      index = found[1] && found[1]['Game_Map#events_xy_nt'] != :native && HardRPGKnownMethods.same?(found[1])
      memo = found[2] && found[2]['Game_Map#passable?'] != :native && HardRPGKnownMethods.same?(found[2])
      if index
        pos_nt = Game_CharacterBase.instance_method(:pos_nt?)
        pos = Game_CharacterBase.instance_method(:pos?)
        @pos_ok = Hash.new do |h, klass|
          # Owner and location, not ==: before Ruby 3.2 a method looked up from a subclass is never
          # == the same method looked up from its owner.
          same = ->(a, b) { a.owner.equal?(b.owner) && a.source_location == b.source_location }
          h[klass] = same.(klass.instance_method(:pos_nt?), pos_nt) && same.(klass.instance_method(:pos?), pos)
        end
      end
      # Both texts are known: Venima's takes 7 arguments, the plain one 6.
      plain = Game_Map.instance_method(:find_path).parameters.size == 6
      Game_Map.prepend(plain ? SearchPlain : Search)
      Game_Map.prepend(Index) if index
      Game_Map.prepend(Memo) if memo
      @status = "on (#{plain ? 'plain, ' : ''}index #{index ? 'on' : 'off'}, memo #{memo ? 'on' : 'off'})"
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end

  module Index
    def events_xy_nt(x, y)
      index = @hardrpg_jet_index
      return super unless index && Integer === x && Integer === y
      row = index[x]
      list = row && row[y]
      list ? list.dup : []
    end

    # {x => {y => [events]}} of the events that are not pass-through, in @events order; nil when
    # an event's class has its own pos? or a position is not an Integer.
    def hardrpg_jet_index
      ok = HardRPGJetPath.pos_ok
      index = {}
      @events.each_value do |event|
        return nil unless ok[event.class]
        next if event.instance_variable_get(:@through)
        x = event.instance_variable_get(:@x)
        y = event.instance_variable_get(:@y)
        return nil unless Integer === x && Integer === y
        ((index[x] ||= {})[y] ||= []) << event
      end
      index
    end
  end

  module Memo
    def passable?(x, y, d)
      memo = @hardrpg_jet_memo
      return super unless memo && Integer === x && Integer === y && Integer === d &&
                          x >= 0 && y >= 0 && y < 65536 && d >= 0 && d < 16
      key = (x << 20) | (y << 4) | d
      value = memo[key]
      value.nil? ? (memo[key] = super) : value
    end
  end

  PLAIN = Object.new.freeze # the jump argument of the plain version, which has none

  module Core
    private

    # The route, or :super when the game's own find_path must run.
    def hardrpg_jet_find(tx, ty, sx, sy, dist, jump, char)
      mode = HardRPGJetPath.mode
      return :super unless mode & 1 != 0 && Integer === tx && Integer === ty && Integer === sx &&
                          Integer === sy && Integer === dist && sx >= 0 && sy >= 0 && sy < W
      saved = [@hardrpg_jet_index, @hardrpg_jet_memo]
      @hardrpg_jet_index = mode & 2 != 0 && respond_to?(:hardrpg_jet_index) ? hardrpg_jet_index : nil
      @hardrpg_jet_memo = mode & 4 != 0 ? {} : nil
      # The native events_xy_nt keeps its own per-search index (same premise).
      native_index = mode & 2 != 0 && HardRPGNative.respond_to?(:event_index) && HardRPGNative.event_index(self)
      route = hardrpg_jet_search(tx, ty, sx, sy, dist, jump, char)
      route.equal?(:retry) ? :super : route
    ensure
      HardRPGNative.event_index(nil) if native_index
      @hardrpg_jet_index, @hardrpg_jet_memo = saved if saved
    end

    def hardrpg_jet_search(tx, ty, sx, sy, dist, jump, char)
      return [] if (sx == tx && sy == ty) || (dist > 0 && (sx - tx).abs + (sy - ty).abs <= dist)
      return [] unless [2, 4, 6, 8].any? { |i| char.passable?(tx, ty, i) }
      max = Jet::Pathfinder::MAXIMUM_ITERATIONS
      start = sx * W + sy
      cost = { start => 0 } # every node seen, open or closed
      parent = { start => nil }
      # Open nodes by total cost; within a cost the first added comes first, as Array#min keeps
      # the first of equal nodes.
      buckets = [[start]]
      heads = [0]
      low = 0
      open = 1
      found = []
      iterations = 0
      loop do
        return [] if iterations == max
        iterations += 1
        return [] if open == 0
        low += 1 while (list = buckets[low]).nil? || heads[low] >= list.size
        current = list[heads[low]]
        heads[low] += 1
        open -= 1
        x = current / W
        y = current % W
        found.clear
        d = 2
        while d <= 8
          nx = round_x_with_direction(x, d)
          ny = round_y_with_direction(y, d)
          found << nx << ny if char.passable?(x, y, d)
          d += 2
        end
        step = cost[current] + 1
        i = 0
        while i < found.size
          nx = found[i]
          ny = found[i + 1]
          i += 2
          if (nx == tx && ny == ty) || (dist > 0 && (nx - tx).abs + (ny - ty).abs <= dist)
            return hardrpg_jet_route(nx, ny, current, parent, jump)
          end
          return :retry unless Integer === nx && Integer === ny && nx >= 0 && ny >= 0 && ny < W
          key = nx * W + ny
          next if cost.key?(key)
          cost[key] = step
          parent[key] = current
          total = step + (nx - tx).abs + (ny - ty).abs
          (buckets[total] ||= []) << key
          heads[total] ||= 0
          low = total if total < low
          open += 1
        end
      end
    end

    def hardrpg_jet_route(nx, ny, current, parent, jump)
      node = Node.new(Point.new(nx, ny))
      child = node
      key = current
      while key
        up = Node.new(Point.new(key / W, key % W))
        child.parent = up
        child = up
        key = parent[key]
      end
      node.mark_path
      jump.equal?(PLAIN) ? recreate_path(node) : recreate_path(node, jump)
    end
  end

  module Search
    include Core

    def find_path(tx, ty, sx, sy, dist, jump, char = $game_player)
      route = hardrpg_jet_find(tx, ty, sx, sy, dist, jump, char)
      route.equal?(:super) ? super : route
    end
  end

  module SearchPlain
    include Core

    def find_path(tx, ty, sx, sy, dist, char = $game_player)
      route = hardrpg_jet_find(tx, ty, sx, sy, dist, PLAIN, char)
      route.equal?(:super) ? super : route
    end
  end
end

# Khas Awesome Light Effects: shadows. Block_*#render_shadow clears one strip of a light for every
# pixel column (or row) a wall's shadow covers, a Ruby loop of several hundred clear_rect calls for
# each light with shadows: every frame for a moving light (a lantern), and for each static light on
# a map load. The same slopes are set here, then the engine runs the loop with the same Float
# arithmetic and clears the same strips in one draw. Each class is switched only while its methods
# are the script's text; anything unusual runs the script's own loop.
module HardRPGKhasShadows
  KNOWN = {
    'Block_SL' => %w[1478767641:3248573000:234 1868431261:3372878644:33 455519482:3369077555:33],
    'Block_SR' => %w[1871759265:1251298339:239 1868431261:3372878644:33 455519482:3369077555:33],
    'Block_IL' => %w[1720142286:2120241444:265 1868431261:3372878644:33 455519482:3369077555:33],
    'Block_IR' => %w[3972344169:703484669:270 1868431261:3372878644:33 455519482:3369077555:33],
    'Block_WL' => %w[2474174396:3248179783:234 1868431261:3372878644:33 455519482:3369077555:33],
    'Block_WR' => %w[2764837892:1250905122:239 1868431261:3372878644:33 455519482:3369077555:33],
    'Block_SU' => %w[4075887539:2732614210:325 3597526642:3469938685:52 4065797967:3465023486:52],
    'Block_SD' => %w[742787775:3108987832:326 3597526642:3469938685:52 4065797967:3465023486:52],
  }.freeze
  HELPERS = { 'Block_SU' => %w[shadow_ix shadow_fx], 'Block_SD' => %w[shadow_ix shadow_fx] }.freeze

  # Left-facing walls (columns from the wall to the light's far edge), right-facing walls.
  module SL
    def render_shadow(phx, phy, sx, sy, range, bitmap)
      @m1 = (@y1-sy)/(@x1-sx)
      @n1 = sy - @m1*sx
      @m2 = (@y2-sy)/(@x2-sx)
      @n2 = sy - @m2*sx
      super unless bitmap.__hardrpg_khas_strips(0, @x1, sx+range, @m1, @n1, @m2, @n2, phx, phy,
                                                 HardRPGKhasShadows.pad(self), 0, 0)
    end
  end
  module SR
    def render_shadow(phx, phy, sx, sy, range, bitmap)
      @m1 = (@y1-sy)/(@x1-sx)
      @n1 = sy - @m1*sx
      @m2 = (@y2-sy)/(@x2-sx)
      @n2 = sy - @m2*sx
      super unless bitmap.__hardrpg_khas_strips(0, (sx-range).to_i, @x1, @m1, @n1, @m2, @n2, phx, phy,
                                                 HardRPGKhasShadows.pad(self), 0, 0)
    end
  end
  module IL
    def render_shadow(phx, phy, sx, sy, range, bitmap)
      @m1 = (@y1-sy)/(@x1-sx)
      @n1 = @y1 - @m1*@x1
      @m2 = (@y2-sy)/(@x2-sx)
      @m2 = 0 if @m2 > 0
      @n2 = @y2 - @m2*@x2
      super unless bitmap.__hardrpg_khas_strips(1, @x1, sx+range, @m1, @n1, @m2, @n2, phx, phy, 3, 0, 0)
    end
  end
  module IR
    def render_shadow(phx, phy, sx, sy, range, bitmap)
      @m1 = (@y1-sy)/(@x1-sx)
      @n1 = @y1 - @m1*@x1
      @m2 = (@y2-sy)/(@x2-sx)
      @m2 = 0 if @m2 < 0
      @n2 = @y2 - @m2*@x2
      super unless bitmap.__hardrpg_khas_strips(1, (sx-range).to_i, @x1, @m1, @n1, @m2, @n2, phx, phy, 3, 0, 0)
    end
  end
  module SU
    def render_shadow(phx, phy, sx, sy, range, bitmap)
      acc = HardRPGKhasShadows.acc(self)
      if @x1 == sx
        @m1 = nil
      else
        @m1 = (@y1-sy)/(@x1-sx)
        @m1 += acc if @m1 < -acc
        @n1 = @y1 - @m1*@x1
      end
      if @x2 == sx
        @m2 = nil
      else
        @m2 = (@y2-sy)/(@x2-sx)
        @n2 = sy - @m2*sx
      end
      super unless bitmap.__hardrpg_khas_strips(2, @y1, sy+range, @m1, @n1, @m2, @n2, phx, phy, 0, @x1, @x2)
    end
  end
  module SD
    def render_shadow(phx, phy, sx, sy, range, bitmap)
      acc = HardRPGKhasShadows.acc(self)
      if @x1 == sx
        @m1 = nil
      else
        @m1 = (@y1-sy)/(@x1-sx)
        @m1 -= acc if @m1 > acc
        @n1 = sy - @m1*sx
      end
      if x2 == sx
        @m2 = nil
      else
        @m2 = (@y2-sy)/(@x2-sx)
        @n2 = sy - @m2*sx
      end
      super unless bitmap.__hardrpg_khas_strips(2, (sy-range).to_i, @y1, @m1, @n1, @m2, @n2, phx, phy, 0, @x1, @x2)
    end
  end
  MODULES = { 'Block_SL' => SL, 'Block_WL' => SL, 'Block_SR' => SR, 'Block_WR' => SR,
              'Block_IL' => IL, 'Block_IR' => IR, 'Block_SU' => SU, 'Block_SD' => SD }.freeze
  PAD = { 'Block_SL' => 3, 'Block_SR' => 3, 'Block_WL' => 2, 'Block_WR' => 2 }.freeze

  @status = nil
  @pads = {}
  @accs = {}
  class << self
    attr_reader :status

    def pad(surface)
      @pads[surface.class]
    end

    def acc(surface)
      @accs[surface.class]
    end

    def install
      return @status if @status
      return @status = 'off (disabled)' if $hardrpg_vxace_map_speedups == false || $hardrpg_khas_shadows == false
      return @status = 'off (no script)' unless defined?(Block_Surface) && defined?(HardRPGNative::Norm) &&
                                                Bitmap.method_defined?(:__hardrpg_khas_strips)
      found = HardRPGVXAceScanCache.fetch(:khas_shadows) do
        KNOWN.each_with_object({}) do |(cname, (render, iy, fy)), out|
          names = HELPERS[cname] || %w[shadow_iy shadow_fy]
          locs = HardRPGKnownMethods.locate("#{cname}#render_shadow" => render, "#{cname}##{names[0]}" => iy,
                                            "#{cname}##{names[1]}" => fy)
          out[cname] = locs if locs
        end
      end
      on = []
      found.each do |cname, locs|
        next unless HardRPGKnownMethods.same?(locs)
        klass = Object.const_get(cname)
        @pads[klass] = PAD[cname]
        @accs[klass] = klass.const_get(:ACC) if %w[Block_SU Block_SD].include?(cname)
        klass.prepend(MODULES[cname])
        on << cname.sub('Block_', '')
      end
      @status = on.empty? ? 'off (other script)' : "on (#{on.join(' ')})"
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# LonaRPG's palette mod (ModScripts/2_LonaBitmapChanger.rb) checks each filter's condition text with
# eval every time it names or builds a character, portrait or HUD image, and Ruby compiles the text
# again each time: 49 short conditions ("if $game_actors.length>0 then ... end"), hundreds of evals
# for one portrait, seconds in the pause menu and on its return to the map on the Vita. Here each
# text becomes a method of BitmapChangerSwapSettings, compiled once, so it runs with the same self and
# constants. A text that could depend on where it runs is still eval'ed in place. Only when
# check_condition is exactly the mod's text (read from the file it was loaded from).
module HardRPGLonaConditions
  KEY = 'BitmapChangerSwapSettings#check_condition'
  DIGEST = '632078187:2775655876:102'
  IN_PLACE = /(?<![.@$:\w])(?:binding|local_variables|__method__|__LINE__|__FILE__|__dir__|caller|return|
               yield|super|block_given\?|eval|instance_variable_get|instance_variable_set)(?![\w?!])/x
  LIMIT = 2048

  @status = nil
  @names = {}
  class << self
    attr_reader :status

    # The compiled method's name for text, or nil to eval it in place.
    def method_for(text)
      name = @names[text]
      return (name == :in_place ? nil : name) unless name.nil?
      return nil unless text.is_a?(String) && @names.size < LIMIT
      key = text.frozen? ? text : text.dup.freeze
      if text.match?(IN_PLACE)
        @names[key] = :in_place
        return nil
      end
      name = :"__hardrpg_condition_#{@names.size}"
      begin
        BitmapChangerSwapSettings.class_eval("def #{name}\n#{text}\nend", '(LonaRPG filter condition)', 0)
      rescue SyntaxError
        # eval in place raises it, as the mod did
        @names[key] = :in_place
        return nil
      end
      BitmapChangerSwapSettings.send(:private, name)
      @names[key] = name
    end

    def install
      return if @status
      @status = 'off'
      return unless defined?(BitmapChangerSwapSettings) && defined?(HardRPGNative::Norm)
      um = (BitmapChangerSwapSettings.instance_method(:check_condition) rescue nil)
      return @status = 'off (no method)' unless um && um.owner.equal?(BitmapChangerSwapSettings)
      file, line = um.source_location
      return @status = 'off (not the mod)' unless file.to_s.end_with?('2_LonaBitmapChanger.rb')
      src = (File.binread(file) rescue nil)
      return @status = 'off (no source)' unless src
      text, at = HardRPGNative::Norm.methods(src)[KEY]
      return @status = 'off (other text)' unless text && at == line && HardRPGKnownMethods.digest(text) == DIGEST
      BitmapChangerSwapSettings.prepend(Swap)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end

  module Swap
    def check_condition
      text = condition
      return true if text.nil?
      name = HardRPGLonaConditions.method_for(text)
      return super unless name
      __send__(name)
    rescue StandardError
      false
    end
  end
end

# LonaRPG: Game_Actor#equips runs for every trait and stat lookup (thousands of times a second on a
# busy map). With the game's own text for the anti-crash wrapper (119_ACE_Equip), the method it
# aliases (25_Game_Actor) and Game_BaseItem#object with its is_* checks, the engine does the same
# work in C (HardRPGNative.lona_equips_install in binding/native-events.cpp).
module HardRPGLonaEquips
  WRAPPER = ['119_ACE_Equip.rb', 'Game_Actor#equips', '771488600:2121864799:57']
  ANTI_CRASH = ['119_ACE_Equip.rb', 'Game_Actor#anti_crash_equips', '713792068:2392794931:110']
  BASE = ['25_Game_Actor.rb', 'Game_Actor#equips', '2218401129:3140162095:48']
  ALIAS = :game_actor_equips_aee
  RUBY = :__hardrpg_equips_ruby
  OBJECT = "def object\nreturn $data_skills[@item_id] if is_skill?\nreturn $data_items[@item_id] if is_item?\n" \
           "return $data_weapons[@item_id] if is_weapon?\nreturn $data_armors[@item_id] if is_armor?\nreturn nil"
  KINDS = { is_skill?: 'Skill', is_item?: 'Item', is_weapon?: 'Weapon', is_armor?: 'Armor' }

  @status = nil
  class << self
    attr_reader :status

    def source(um)
      file, = um.source_location
      return nil unless file
      @sources ||= {}
      @sources[file] ||= (File.binread(file).force_encoding('UTF-8') rescue false)
      @sources[file] || nil
    end

    # um is the method with this text at its line in a file named like `file`.
    def text_ok?(um, (file, key, digest))
      return false unless um && um.source_location && um.source_location[0].to_s.end_with?(file)
      src = source(um) or return false
      text, at = HardRPGNative::Norm.methods(src)[key]
      text && at == um.source_location[1] && HardRPGKnownMethods.digest(text) == digest
    end

    # The stock Game_BaseItem#object and its one-line is_* checks.
    def stock_object?
      um = (Game_BaseItem.instance_method(:object) rescue nil)
      return false unless um && um.owner.equal?(Game_BaseItem) && um.source_location
      lines = source(um).to_s.lines
      first = um.source_location[1] - 1
      body = []
      lines[first..].to_a.each do |l|
        n = HardRPGNative::Norm.norm_line(l.chomp)
        break if n == 'end'
        body << n unless n.empty?
      end
      return false unless body.join("\n") == OBJECT
      KINDS.all? do |m, cname|
        im = (Game_BaseItem.instance_method(m) rescue nil)
        next false unless im && im.owner.equal?(Game_BaseItem) && im.source_location &&
                          im.source_location[0] == um.source_location[0]
        line = lines[im.source_location[1] - 1].to_s
        line.gsub(/\s+/, ' ').strip == "def #{m}; @class == RPG::#{cname}; end"
      end
    end

    def install
      return if @status
      @status = 'off'
      return unless defined?(Game_Actor) && defined?(Game_BaseItem) && defined?(HardRPGNative::Norm) &&
                    HardRPGNative.respond_to?(:lona_equips_install)
      wrapper = (Game_Actor.instance_method(:equips) rescue nil)
      return @status = 'off (other equips)' unless wrapper && wrapper.owner.equal?(Game_Actor) && text_ok?(wrapper, WRAPPER)
      anti = (Game_Actor.instance_method(:anti_crash_equips) rescue nil)
      return @status = 'off (other anti_crash_equips)' unless anti && anti.owner.equal?(Game_Actor) && text_ok?(anti, ANTI_CRASH)
      base = (Game_Actor.instance_method(ALIAS) rescue nil)
      return @status = 'off (other base equips)' unless base && base.owner.equal?(Game_Actor) && text_ok?(base, BASE)
      kinds = stock_object? ? [RPG::Skill, RPG::Item, RPG::Weapon, RPG::Armor] : nil
      Game_Actor.send(:alias_method, RUBY, :equips)
      Game_Actor.send(:private, RUBY)
      HardRPGNative.lona_equips_install(Game_Actor, Game_BaseItem, kinds, RUBY)
      @status = kinds ? 'on' : 'on (object in Ruby)'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# LonaRPG's "huge memory" mod (ModScripts/3_LonaBitmapChanger_hugememmonkeyfix.rb) follows Windows heap
# pointers with two RtlMoveMemory calls after every Bitmap.new, to dodge a 32-bit Ruby crash on PCs with
# Bitmaps above 1 GB. There is no such address on the Vita (the check always passes), but it cost about
# a third of the script time of opening and closing the menu. When the method text is the mod's own,
# Bitmap#initialize goes straight to the original constructor; last_row_address is unchanged.
module HardRPGLonaBitmapCheck
  INIT = ['3_LonaBitmapChanger_hugememmonkeyfix.rb', 'Bitmap#initialize', '990356516:2004550217:759']

  @status = nil
  class << self
    attr_reader :status

    # Every frame until the mod's alias exists (it loads with the game's scripts), then once.
    def install
      return if @status
      return unless Bitmap.private_method_defined?(:initialize_pre_failsafe) ||
                    Bitmap.method_defined?(:initialize_pre_failsafe)
      @status = 'off'
      return unless defined?(HardRPGLonaEquips) && defined?(HardRPGNative::Norm)
      um = (Bitmap.instance_method(:initialize) rescue nil)
      return @status = 'off (other initialize)' unless um && um.owner.equal?(Bitmap) &&
                                                       HardRPGLonaEquips.text_ok?(um, INIT)
      Bitmap.send(:define_method, :initialize) do |value1 = nil, value2 = nil|
        value2.nil? ? initialize_pre_failsafe(value1) : initialize_pre_failsafe(value1, value2)
      end
      Bitmap.send(:private, :initialize)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# LonaRPG's input chain: Input.press?/trigger? (its gamepad script) ask WolfPad, then Hime's full-keyboard
# press?/trigger?: six Ruby calls and a block per question, asked dozens of times a frame. When every one
# of those method texts is the game's own, the engine answers both in C (HardRPGNative.lona_input_install);
# anything unusual still goes to the game's methods, kept as __hrpg_lona_press / __hrpg_lona_trigger.
module HardRPGLonaInput
  CHECKS = [
    [:Input, :press?, ['2000_GamePad.rb', 'Input.self#press?', '990555441:784349247:155']],
    [:Input, :trigger?, ['2000_GamePad.rb', 'Input.self#trigger?', '1743433394:2331393058:165']],
    [:Input, :vxa_press?, ['1000_Hime_AllKey.rb', 'Input.self#press?', '432212918:335514762:408']],
    [:Input, :vxa_trigger?, ['1000_Hime_AllKey.rb', 'Input.self#trigger?', '3542781764:1005811359:334']],
    [:WolfPad, :keyboard_key?, ['2000_GamePad.rb', 'WolfPad.self#keyboard_key?', '3576044329:555291570:54']],
    [:WolfPad, :press?, ['2000_GamePad.rb', 'WolfPad.self#press?', '2281182920:2364676229:71']],
    [:WolfPad, :trigger?, ['2000_GamePad.rb', 'WolfPad.self#trigger?', '1465587159:3736279433:74']]
  ].freeze
  # WolfPad.key_holds as 3000_InputMenu.rb redefines it (inside class << self), whitespace aside
  HOLDS = ['def key_holds(symbol, pad_index)', 'return 0 if keyboard_key?(symbol)', 'return 0 if @keys[symbol]<0',
           '@holds[pad_index, @keys[symbol]]', 'end'].map { |l| l.gsub(/\s+/, '') }.freeze

  @status = nil
  class << self
    attr_reader :status

    # The module's own singleton method (past anything prepended to it).
    def own(mod, name)
      sc = mod.singleton_class
      um = (sc.instance_method(name) rescue nil)
      um = um.super_method while um && !um.owner.equal?(sc)
      um
    end

    def holds_ok?
      um = own(WolfPad, :key_holds)
      return false unless um && um.source_location && um.source_location[0].to_s.end_with?('3000_InputMenu.rb')
      src = HardRPGLonaEquips.source(um) or return false
      lines = src.lines[um.source_location[1] - 1, HOLDS.size] or return false
      lines.map { |l| l.gsub(/\s+/, '') } == HOLDS
    end

    # Once the map runs (every script loaded), checked once.
    def install
      return if @status
      return unless defined?(SceneManager) && defined?(Scene_Map) && (SceneManager.scene.is_a?(Scene_Map) rescue false)
      @status = 'off'
      return unless defined?(WolfPad) && defined?(HardRPGLonaEquips) && defined?(HardRPGNative::Norm) &&
                    HardRPGNative.respond_to?(:lona_input_install)
      bad = CHECKS.find do |m, n, t|
        !HardRPGLonaEquips.text_ok?(own(Object.const_get(m), n), t)
      end
      return @status = "off (#{bad[0]}.#{bad[1]})" if bad
      return @status = 'off (key_holds)' unless holds_ok?
      # From the method objects: alias_method would find a module prepended to Input first.
      Input.singleton_class.send(:define_method, :__hrpg_lona_press, own(Input, :press?))
      Input.singleton_class.send(:define_method, :__hrpg_lona_trigger, own(Input, :trigger?))
      HardRPGNative.lona_input_install(Input, WolfPad, :__hrpg_lona_press, :__hrpg_lona_trigger)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# LonaRPG's map HUD redraws all eight hotkey icons (clear, icon, frame, letter text) after every step:
# handle_on_move sets skill_changed. Each icon slot's pixels depend only on the arguments and the
# roster / X-icon flags, so a slot whose inputs did not change since it was drawn is left as it is.
# Only when both draw methods are the game's own lines (whitespace aside).
module HardRPGLonaHotkeys
  FILE = '102_01_map_hud.rb'
  CHECKS = { draw_hotkey_icon_from_string: [21, 1426625574], draw_hotkey_icon_from_skill: [22, 2296795139] }.freeze

  @status = nil
  class << self
    attr_reader :status

    def lines_ok?(klass, name, file, count, crc)
      um = (klass.instance_method(name) rescue nil)
      return false unless um && um.owner.equal?(klass) && um.source_location &&
                          um.source_location[0].to_s.end_with?(file)
      src = HardRPGLonaEquips.source(um) or return false
      lines = src.lines[um.source_location[1] - 1, count] or return false
      Zlib.crc32(lines.map { |l| l.gsub(/\s+/, '') }.join("\n")) == crc
    end

    def text_ok?(name, (count, crc))
      lines_ok?(Map_Hud, name, FILE, count, crc)
    end

    def install
      return if @status
      @status = 'off'
      return unless defined?(Map_Hud) && defined?(HardRPGLonaEquips) && defined?(Zlib)
      bad = CHECKS.find { |n, c| !text_ok?(n, c) }
      return @status = "off (#{bad[0]})" if bad
      CHECKS.each_key do |name|
        orig = :"__hrpg_hk_#{name}"
        Map_Hud.send(:alias_method, orig, name)
        Map_Hud.send(:private, orig)
        Map_Hud.send(:define_method, name) do |original_bitmap, hotkey_sprite, icon_index, sort_index, sym|
          bmp = hotkey_sprite.bitmap
          key = [name, bmp.__id__, original_bitmap.__id__, icon_index, sym,
                 @roster_need_display ? @player.slot_RosterCurrent : nil, @display_X_icon ? @icon_no_item : nil]
          memo = (@__hrpg_hk ||= {})
          slot = [hotkey_sprite.__id__, sort_index]
          if memo[slot] == key && !bmp.disposed?
            @display_X_icon = false
            HardRPGLonaHotkeys.skipped += 1
            next nil
          end
          memo[slot] = key
          send(orig, original_bitmap, hotkey_sprite, icon_index, sort_index, sym)
        end
      end
      @skipped = 0
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end

    attr_accessor :skipped
  end
end

# LonaRPG's save and load screens build all 40 slot windows at once; each opens its save file
# (Marshal header) and draws its text, though four rows show. Off-screen slot windows draw when
# they first scroll into view (or when modded_data is requested).
module HardRPGLonaSaveList
  FILE = '72_Window_SaveFile.rb'
  CHECKS = { initialize: [9, 158460930], refresh: [20, 92473488] }.freeze

  module Window
    def refresh
      return super unless @__hrpg_defer
      @__hrpg_defer = false
      @__hrpg_pending = true
    end

    def hrpg_lazy_draw
      return unless @__hrpg_pending
      @__hrpg_pending = false
      refresh
    end

    def hrpg_on_screen?
      vp = viewport
      return true unless vp && !vp.disposed?
      top = y - vp.oy
      top + height > 0 && top < vp.rect.height
    end

    def update
      hrpg_lazy_draw if @__hrpg_pending && hrpg_on_screen?
      super
    end

    def modded_data
      hrpg_lazy_draw
      super
    end
  end

  module Scene
    def start
      begin
        HardRPGLonaSaveList.lazy = true
        super
      ensure
        HardRPGLonaSaveList.lazy = false
      end
      (@savefile_windows || []).each { |w| w.hrpg_lazy_draw if w.hrpg_on_screen? }
    end
  end

  @status = nil
  @lazy = false
  class << self
    attr_reader :status
    attr_accessor :lazy

    def install
      return if @status
      return unless defined?(SceneManager) && (SceneManager.scene rescue nil)
      @status = 'off'
      return unless defined?(Window_SaveFile) && defined?(Scene_File) && defined?(HardRPGLonaHotkeys)
      bad = CHECKS.find { |n, (c, crc)| !HardRPGLonaHotkeys.lines_ok?(Window_SaveFile, n, FILE, c, crc) }
      return @status = "off (#{bad[0]})" if bad
      Window_SaveFile.send(:prepend, Window)
      Scene_File.send(:prepend, Scene)
      Window_SaveFile.send(:prepend, Module.new do
        define_method(:initialize) do |height, index|
          @__hrpg_defer = HardRPGLonaSaveList.lazy && index < (DataManager.saveFileMAX - 2 rescue 0)
          super(height, index)
        end
      end)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# LonaRPG's main menu builds all nine pages at once on open, though only one shows.
# Build each page lazily on first show or non-trivial method call (clearing lazy while
# instantiating so Scene_Menu#start's initial switch_page cannot recurse).
module HardRPGLonaMenuPages
  FILE = '170_menu_base.rb'
  PAGES = %w[Menu_MainStats Menu_HealthStats Menu_SexStats Menu_Equips Menu_Items
             Menu_SkillAndHotkey Menu_Traits Menu_Quests Menu_System].freeze
  SCENE_CHECKS = { start: [33, 4294939920] }.freeze
  CONTENTS_CHECKS = { initialize: [4, 2718273823], process_ok: [6, 358237359], update: [3, 3838311895],
                      refresh: [3, 104292958], switch_page: [6, 43206492], dispose: [3, 1320010461],
                      turn_off: [3, 1495501585] }.freeze

  class Page
    def initialize(klass, args, block)
      @klass = klass
      @args = args
      @block = block
      @page = nil
    end

    def hrpg_page(shown = false)
      return @page if @page
      prev = HardRPGLonaMenuPages.lazy
      HardRPGLonaMenuPages.lazy = false
      begin
        @page = @klass.new(*@args, &@block)
      ensure
        HardRPGLonaMenuPages.lazy = prev
      end
      HardRPGLonaMenuPages.built += 1
      @page.hide unless shown
      @page
    end

    def show
      hrpg_page(true).show
    end

    def hide
      @page.hide if @page
    end

    def update
      @page.update if @page
    end

    def refresh
      @page.refresh if @page
    end

    def dispose
      @page.dispose if @page
    end

    def is_a?(k)
      @page ? @page.is_a?(k) : (@klass <= k || super)
    end
    alias kind_of? is_a?

    def respond_to_missing?(name, priv = false)
      @page ? @page.respond_to?(name, priv) : (@klass.method_defined?(name) || (priv && @klass.private_method_defined?(name)))
    end

    def method_missing(name, *args, &block)
      page = hrpg_page
      return super unless page.respond_to?(name, true)
      page.__send__(name, *args, &block)
    end
  end

  module PageNew
    def new(*args, &block)
      return super unless HardRPGLonaMenuPages.lazy && HardRPGLonaMenuPages.lazy_class?(self)
      HardRPGLonaMenuPages::Page.new(self, args, block)
    end
  end

  module Scene
    def start
      begin
        HardRPGLonaMenuPages.lazy = true
        super
      ensure
        HardRPGLonaMenuPages.lazy = false
      end
    end
  end

  @status = nil
  @lazy = false
  @built = 0
  @classes = nil
  class << self
    attr_reader :status
    attr_accessor :lazy, :built

    def lazy_class?(klass)
      @classes.include?(klass)
    end

    def install
      return if @status
      return unless defined?(SceneManager) && (SceneManager.scene rescue nil)
      @status = 'off'
      return unless defined?(Scene_Menu) && defined?(Menu_Contents) && defined?(Menu_ContentBase) &&
                    defined?(HardRPGLonaHotkeys)
      bad = SCENE_CHECKS.find { |n, (c, crc)| !HardRPGLonaHotkeys.lines_ok?(Scene_Menu, n, FILE, c, crc) } ||
            CONTENTS_CHECKS.find { |n, (c, crc)| !HardRPGLonaHotkeys.lines_ok?(Menu_Contents, n, FILE, c, crc) }
      return @status = "off (#{bad[0]})" if bad
      classes = PAGES.map { |n| Object.const_defined?(n) ? Object.const_get(n) : nil }
      return @status = 'off (pages)' unless classes.all? { |k| k.is_a?(Class) && k < Menu_ContentBase }
      @classes = classes
      Menu_ContentBase.singleton_class.send(:prepend, PageNew)
      Scene_Menu.send(:prepend, Scene)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# LonaRPG's Menu_Traits builds 81 individual 26x26 bitmaps (59 of them blank) plus 5 basic-trait
# bitmaps by blitting from Iconset/32px_iconset on every menu open (~570 ms on Vita). Borrow the
# cached sheets with src_rect instead, and draw acquired-trait check badges on lightweight overlay
# sprites so zero per-icon bitmaps are allocated or blitted.
module HardRPGLonaMenuTraits
  FILE = '182_menu_04traits_2_UI.rb'
  CHECKS = {
    create_basic_trait_list: [14, 2808498315],
    create_gift_trait_list:  [23, 4250287849],
    refresh_trait_icon:      [27, 1878781118],
    dispose:                 [29, 1152389051]
  }.freeze

  module Fast
    def create_basic_trait_list
      @mouse_basic_trait_rect = []
      sheet = Cache.system('32px_iconset')
      @basic_trait_icons = Array.new(@basic_trait_list.size) do |index|
        trait_id = @basic_trait_list[index][0]
        spr = Sprite.new(@viewport)
        spr.bitmap = sheet
        spr.src_rect.set(trait_id % 8 * 32, trait_id / 8 * 32, 32, 32)
        bx = 156 + 8 + 33 * index
        by = 38
        spr.x = bx + 2
        spr.y = by + 2
        spr.visible = true
        @mouse_basic_trait_rect << [bx, by, 36, 36]
        spr
      end
    end

    def create_gift_trait_list
      @mouse_gift_trait_rect = []
      @__hrpg_gift_badges = {}
      iconset = Cache.system('Iconset')
      @gift_trait_icons = Array.new(@gift_traits.size) do |index|
        trait_id = @gift_traits[index]
        next if trait_id.nil?
        spr = Sprite.new(@viewport)
        gx = 365 + index % 9 * 26
        gy = 67 + (index / 9 * 26)
        @mouse_gift_trait_rect << [gx, gy, 26, 26]
        if trait_id == @blank_trait_state_id
          spr.x = gx
          spr.y = gy
          spr.visible = false
        else
          icon_index = trait_id.is_a?(String) ? $data_StateName[trait_id].icon_index : 0
          if icon_index.is_a?(String)
            spr.bitmap = Cache.normal_bitmap(icon_index)
            spr.src_rect.set(0, 0, 24, 24)
          else
            spr.bitmap = iconset
            spr.src_rect.set(icon_index % 16 * 24, icon_index / 16 * 24, 24, 24)
          end
          spr.x = gx + 1
          spr.y = gy + 1
        end
        spr
      end
      @gift_trait_icons
    end

    def refresh_trait_icon
      trait_addable_list = @actor.gift_trait_addable_list(@gift_trait_selected)
      @__hrpg_gift_badges ||= {}
      iconset = nil
      @gift_trait_icons.each_with_index do |spr, index|
        gift_trait_id = @gift_traits[index]
        next if spr.nil? || gift_trait_id == @blank_trait_state_id
        trait_id = gift_trait_id
        case trait_addable_list[trait_id]
        when 0
          spr.blend_type = 0
          spr.opacity = 255
        when 1
          spr.blend_type = 0
          spr.opacity = 128
        when 2
          spr.blend_type = 2
          spr.opacity = 50
        when 3
          spr.blend_type = 1
          spr.opacity = 255
        when 4
          spr.blend_type = 1
          spr.opacity = 128
        end
        if @actor.state_stack(trait_id) >= 1
          badge = @__hrpg_gift_badges[index]
          unless badge
            iconset ||= Cache.system('Iconset')
            badge = Sprite.new(@viewport)
            badge.bitmap = iconset
            badge.src_rect.set(657 % 16 * 24, 657 / 16 * 24, 24, 24)
            badge.x = spr.x
            badge.y = spr.y
            badge.z = spr.z + 1
            @__hrpg_gift_badges[index] = badge
          end
          badge.blend_type = spr.blend_type
          badge.opacity = spr.opacity
          badge.visible = true
        elsif (badge = @__hrpg_gift_badges[index])
          badge.visible = false
        end
      end
    end

    def dispose
      @basic_trait_screen.bitmap.dispose if @basic_trait_screen && @basic_trait_screen.bitmap && !@basic_trait_screen.bitmap.disposed?
      @basic_trait_screen.dispose if @basic_trait_screen && !@basic_trait_screen.disposed?
      @accept_sprite_red.bitmap.dispose
      @accept_sprite_red.dispose
      @accept_sprite_green.bitmap.dispose
      @accept_sprite_green.dispose
      @back.bitmap.dispose
      @back.dispose
      @total_point_sprite.bitmap.dispose
      @total_point_sprite.dispose
      @info_panel.bitmap.dispose
      @info_panel.dispose
      @local_cursor.dispose
      @gift_flashing.each { |f| f.dispose if f.respond_to?(:dispose) }
      (@__hrpg_gift_badges || {}).each_value { |b| b.dispose unless b.disposed? }
      @gift_trait_icons.each { |gt_icon| gt_icon.dispose if gt_icon }
      @basic_trait_icons.each { |bt_icon| bt_icon.dispose if bt_icon }
      Menu_ContentBase.instance_method(:dispose).bind(self).call
    end
  end

  @status = nil
  class << self
    attr_reader :status

    def install
      return if @status
      return unless defined?(SceneManager) && (SceneManager.scene rescue nil)
      @status = 'off'
      return unless defined?(Menu_Traits) && defined?(HardRPGLonaHotkeys)
      bad = CHECKS.find { |n, (c, crc)| !HardRPGLonaHotkeys.lines_ok?(Menu_Traits, n, FILE, c, crc) }
      return @status = "off (#{bad[0]})" if bad
      Menu_Traits.send(:prepend, Fast)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# LonaRPG's Lona_Portrait#assemble_portrait allocates a brand-new canvas Bitmap and fills it with
# Color(0, 255, 0, 0) on every hit/mood change without disposing the old bitmap, forcing a fresh
# allocation + CPU blit readback every time. Reuse the existing GPU bitmap via clear when its
# dimensions match so all portrait-layer blits stay fast on the GPU with zero leaks.
module HardRPGLonaPortrait
  FILE = '09_Lona_Portrait.rb'
  CHECK = [22, 2096181541].freeze

  module Fast
    def assemble_portrait
      return if !@parts_changed
      cw = @canvas[0]
      ch = @canvas[1]
      old = @portrait ? @portrait.bitmap : nil
      if old && !old.disposed? && old.width == cw && old.height == ch
        prt = old
        prt.clear
      else
        old.dispose if old && !old.disposed?
        prt = Bitmap.new(cw, ch)
        @portrait.bitmap = prt
      end
      @prts.each do |part|
        bmp = part.bitmap
        next if bmp.nil?
        begin
          opa = @part_key_blacklist.include?(part.part_name) ? 0 : part.opacity
          opa = 255 if opa.nil?
          next if opa == 0
          prt.blt(part.posX, part.posY, bmp, bmp.rect, opa)
        rescue => err
          p "Portrait missing file err.message=>#{err.message}"
        end
      end
      @parts_changed = false
    end
  end

  @status = nil
  class << self
    attr_reader :status

    def install
      return if @status
      return unless defined?(SceneManager) && (SceneManager.scene rescue nil)
      @status = 'off'
      return unless defined?(Lona_Portrait) && defined?(HardRPGLonaHotkeys)
      return @status = 'off (crc)' unless HardRPGLonaHotkeys.lines_ok?(Lona_Portrait, :assemble_portrait, FILE, *CHECK)
      Lona_Portrait.send(:prepend, Fast)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# LonaRPG's Text#parse reads dialog files using O(N^2) Array#shift and a regex match per line,
# causing ~200 ms stalls when a new dialog/popup file loads mid-combat. Linear UTF-8-safe scan
# produces identical blocks ~4-10x faster.
module HardRPGLonaTextParse
  FILE = '121_Dialog_Control_System.rb'
  CHECK = [28, 2984519827].freeze

  module Fast
    def parse(string)
      blocks = {}
      lines = string.split("\n")
      n = lines.size
      i = 0
      while i < n
        line = lines[i]
        i += 1
        next if line.empty? || line.getbyte(0) == 35
        id = line
        boxes = []
        while i < n
          line = lines[i]
          i += 1
          next if line.getbyte(0) == 35
          break if line.empty?
          if line.include?(':') && line.getbyte(0) != 58
            name, body = line.split(':', 2)
            body = body.byteslice(1, body.bytesize - 1) if body.getbyte(0) == 32
            boxes << "#{name}\n#{body}"
          else
            boxes << line
          end
        end
        blocks[id] = boxes.join("\f")
      end
      blocks
    end
  end

  @status = nil
  class << self
    attr_reader :status

    def install
      return if @status
      return unless defined?(SceneManager) && (SceneManager.scene rescue nil)
      @status = 'off'
      return unless defined?(Text) && defined?(HardRPGLonaHotkeys)
      return @status = 'off (crc)' unless HardRPGLonaHotkeys.lines_ok?(Text, :parse, FILE, *CHECK)
      Text.send(:prepend, Fast)
      @status = 'on'
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# LonaRPG's periodic 60-frame Game_Actor#refresh and per-step HUD skill_sealed? checks re-parse
# every equipment item's note text via ItemConfigs#lona_effect, rebuild feature_objects.uniq
# dozens of times per frame while equips and states have not changed, and allocate sorted item
# arrays in calculate_weight_carried. Strictly gated on LonaRPG's exact method CRCs.
module HardRPGLonaActorRefresh
  ITEM_FILE = 'ItemConfig.rb'
  ACTOR_FILE = '25_Game_Actor.rb'
  BATTLER_FILE = '23_Game_BattlerBase.rb'
  ITEM_CHECK = [8, 2321613511].freeze
  REFRESH_CHECK = [12, 2568610271].freeze
  FO_CHECK = [4, 2572721841].freeze
  WEIGHT_CHECK = [14, 686618532].freeze
  BATTLER_CHECKS = {
    wtype_sealed?: [4, 3580833806],
    atype_sealed?: [4, 3014585421],
    equip_wtype_ok?: [5, 2476133149],
    equip_atype_ok?: [5, 3267118808],
    added_skills: [8, 3545069816],
    skill_sealed?: [4, 1100352358]
  }.freeze

  module LonaEffectFast
    def lona_effect
      return [] if @configured == false
      return @lona_effect if @configured && !@lona_effect.nil?
      super
    end
  end

  module BattlerFast
    def hrpg_feature_objects_uniq
      feature_objects.uniq
    end

    def wtype_sealed?(wtype_id)
      hrpg_feature_objects_uniq.each { |o| return true if o.wtype_seal.include?(wtype_id) }
      false
    end

    def atype_sealed?(atype_id)
      hrpg_feature_objects_uniq.each { |o| return true if o.atype_seal.include?(atype_id) }
      false
    end

    def equip_wtype_ok?(wtype_id)
      hrpg_feature_objects_uniq.each { |o| return true if o.wtype_okay(wtype_id) }
      false
    end

    def equip_atype_ok?(atype_id)
      hrpg_feature_objects_uniq.each { |o| return true if o.atype_okay(atype_id) }
      false
    end

    def added_skills
      tmp = []
      hrpg_feature_objects_uniq.each { |o| tmp |= o.added_skills }
      tmp
    end

    def skill_sealed?(skill_id)
      hrpg_feature_objects_uniq.each { |o| return true if o.skill_sealed.include?(skill_id) }
      false
    end
  end

  module ActorRefresh
    def hrpg_fo_sync
      eq = equips
      st = @states
      cid = @class_id
      aid = @actor_id
      if @__hrpg_fo_valid && @__hrpg_fo_cid == cid && @__hrpg_fo_aid == aid &&
         @__hrpg_fo_st == st && @__hrpg_fo_eq == eq
        return
      end
      res = super_feature_objects
      @__hrpg_fo_cid = cid
      @__hrpg_fo_aid = aid
      @__hrpg_fo_st = st.is_a?(Array) ? st.dup : st
      @__hrpg_fo_eq = eq.is_a?(Array) ? eq.dup : eq
      @__hrpg_fo_val = res
      @__hrpg_fo_uniq = res.uniq
      @__hrpg_fo_valid = true
    end

    def feature_objects
      hrpg_fo_sync
      @__hrpg_fo_val
    end

    def hrpg_feature_objects_uniq
      hrpg_fo_sync
      @__hrpg_fo_uniq
    end

    def super_feature_objects
      # Game_Actor#feature_objects original body via super
      # Defined cleanly via alias in install so we avoid recursive super calls
      __hrpg_orig_feature_objects
    end
  end

  module WeightFast
    def calculate_weight_carried
      gp = $game_party
      items_h = gp.instance_variable_get(:@items)
      weapons_h = gp.instance_variable_get(:@weapons)
      armors_h = gp.instance_variable_get(:@armors)
      return super unless items_h.is_a?(Hash) && weapons_h.is_a?(Hash) && armors_h.is_a?(Hash)
      w = 0
      di = $data_items
      items_h.each { |id, n| next unless n && n > 0; itm = di[id]; w += n * itm.weight if itm }
      dw = $data_weapons
      weapons_h.each { |id, n| next unless n && n > 0; itm = dw[id]; w += n * itm.weight if itm }
      da = $data_armors
      armors_h.each { |id, n| next unless n && n > 0; itm = da[id]; w += n * itm.weight if itm }
      equips.each { |eqp| w += eqp.weight if eqp }
      @weight_carried = w.round(3)
    end
  end

  @status = nil
  class << self
    attr_reader :status

    def install
      return if @status
      @status = 'off'
      return unless defined?(ItemConfigs) && defined?(Game_Actor) && defined?(Game_BattlerBase) &&
                    defined?(HardRPGLonaHotkeys)
      ok_item = HardRPGLonaHotkeys.lines_ok?(ItemConfigs, :lona_effect, ITEM_FILE, *ITEM_CHECK)
      ok_actor = HardRPGLonaHotkeys.lines_ok?(Game_Actor, :refresh, ACTOR_FILE, *REFRESH_CHECK) &&
                 HardRPGLonaHotkeys.lines_ok?(Game_Actor, :feature_objects, ACTOR_FILE, *FO_CHECK)
      ok_battler = BATTLER_CHECKS.all? { |n, (c, crc)| HardRPGLonaHotkeys.lines_ok?(Game_BattlerBase, n, BATTLER_FILE, c, crc) }
      ok_weight = HardRPGLonaHotkeys.lines_ok?(Game_Actor, :calculate_weight_carried, ACTOR_FILE, *WEIGHT_CHECK)
      return @status = 'off (crc)' unless ok_item || ok_actor || ok_weight
      ItemConfigs.send(:prepend, LonaEffectFast) if ok_item
      if ok_actor
        Game_Actor.send(:alias_method, :__hrpg_orig_feature_objects, :feature_objects)
        Game_Actor.send(:private, :__hrpg_orig_feature_objects)
        Game_BattlerBase.send(:prepend, BattlerFast) if ok_battler
        Game_Actor.send(:prepend, ActorRefresh)
      end
      Game_Actor.send(:prepend, WeightFast) if ok_weight
      @status = "on (item=#{ok_item} actor=#{ok_actor} battler=#{ok_battler} weight=#{ok_weight})"
    rescue StandardError => e
      @status = "off (#{e.class})"
    end
  end
end

# rgss_main runs once every script section is defined, and loads the database first.
# define_method, as in crash_rescue.rb: the engine runs postload scripts from inside rgss_main, and
# a `def` inside `module Kernel` would give them Kernel as their namespace.
if Kernel.respond_to?(:rgss_main, true)
  Kernel.send(:alias_method, :hardrpg_database_load_rgss_main, :rgss_main)
  Kernel.send(:private, :hardrpg_database_load_rgss_main)
  Kernel.send(:define_method, :rgss_main) do |*args, &block|
    HardRPGDatabaseLoad.wrap
    hardrpg_database_load_rgss_main(*args, &block)
  end
  Kernel.send(:private, :rgss_main)
end

# Installed at the first map frame: checking the game's scripts takes up to a second on the Vita for a
# big game, which would hold up its title screen; a map load already waits for files.
class << Graphics
  alias_method :hardrpg_vxace_map_speedups_update, :update
  def update(*args)
    # The first save is loaded before any map frame (title or load screen): this one goes in at once.
    HardRPGLoadGC.install unless HardRPGLoadGC.status
    HardRPGLonaBitmapCheck.install unless HardRPGLonaBitmapCheck.status
    HardRPGLonaInput.install unless HardRPGLonaInput.status
    HardRPGLonaSaveList.install unless HardRPGLonaSaveList.status
    HardRPGLonaMenuPages.install unless HardRPGLonaMenuPages.status
    HardRPGLonaMenuTraits.install unless HardRPGLonaMenuTraits.status
    HardRPGLonaPortrait.install unless HardRPGLonaPortrait.status
    HardRPGLonaTextParse.install unless HardRPGLonaTextParse.status
    if !HardRPGRefreshFilter.status && defined?(SceneManager) && defined?(Scene_Map) &&
       (SceneManager.scene.is_a?(Scene_Map) rescue false)
      HardRPGRefreshFilter.install
      HardRPGAnimeChipSpeedup.install
      HardRPGSwitchSkip.install
      HardRPGOffscreenSprites.install
      HardRPGJetPath.install
      HardRPGPictureBlank.install
      HardRPGKhasShadows.install
      HardRPGSpriteScripts.install
      HardRPGSteadySprites.install
      HardRPGNoteEval.install
      HardRPGLonaConditions.install
      HardRPGLonaEquips.install
      HardRPGLonaHotkeys.install
      HardRPGLonaActorRefresh.install
      HardRPGBattlePrefetch.install
      HardRPGEnemyGauge.install
      HardRPGStatusRedraw.install
      HardRPGCacheLookup.install
      HardRPGBattlerChecks.install
      HardRPGTomoaky.install
      HardRPGFeatureLists.install
      HardRPGObjects.install
      HardRPGBattleFace.install
      HardRPGLazyRows.install
      HardRPGPartyUsable.install
      HardRPGBattleLog.install
      HardRPGVXAceScanCache.save
    end
    hardrpg_vxace_map_speedups_update(*args)
  end
end
