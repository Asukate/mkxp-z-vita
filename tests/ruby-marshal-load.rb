# Marshal.load behaviour that the Vita patch's chunked link table must keep.
# Run it with a host Ruby built from the patched tree (tests/ruby-marshal-load.py
# --ruby), or with any Ruby to check the test itself.

def check(name)
  raise "FAIL #{name}" unless yield
end

class Command
  attr_accessor :code, :indent, :parameters
  def initialize(code, indent, parameters)
    @code, @indent, @parameters = code, indent, parameters
  end
end

class Custom
  attr_reader :value
  def initialize(value); @value = value; end
  def marshal_dump; [@value]; end
  def marshal_load(a); @value = a[0]; end
end

class Legacy
  attr_reader :bytes
  def initialize(bytes); @bytes = bytes; end
  def _dump(_level); @bytes; end
  def self._load(bytes); new(bytes); end
end

# Links that point back across many chunk boundaries (a chunk is 4096 links).
shared = 'shared string'
shared_list = [1, 2, 3]
first = Command.new(0, 0, shared_list)
rows = (0...20_000).map do |i|
  Command.new(i % 400, i % 7, i % 3 == 0 ? shared_list : [i, shared, first, i.to_s])
end
loaded = Marshal.load(Marshal.dump([first, rows, shared]))
check('first back-link') { loaded[1].each_with_index.all? { |c, i| i % 3 == 0 || c.parameters[2].equal?(loaded[0]) } }
check('shared array') { loaded[1].each_with_index.all? { |c, i| i % 3 != 0 || c.parameters.equal?(loaded[0].parameters) } }
check('shared string') { loaded[1][1].parameters[1].equal?(loaded[2]) && loaded[2] == shared }
check('binary string') { s = '618b80d52574b77700347504a54315b37b93acdc0aff0d0500a730b712c632be'.b; Marshal.load(Marshal.dump(s)) == s }
check('binary hash key') { k = 'c447bc9b86f7e45a4884909c6b3980687472b085fdb16eafc07f74bcd41aba06'.b; Marshal.load(Marshal.dump({ k => 1 }))[k] == 1 }
check('binary array') { a = ['44dfedf8f152a1a39d011285b9c9f1d55d5c938165e78a531749c83a53e4999d'.b, 1]; Marshal.load(Marshal.dump(a)) == a }
check('binary struct') { S = Struct.new(:v); o = S.new('1c5ea4f8f8d614afec24302aa90e201ecbad1826b57a1c7d7244b9a9d098f5ef'.b); Marshal.load(Marshal.dump(o)).v == o.v }
check('binary nested') { a = [['aaffc487c8fa217bb291450f33d3b991453c1c9018b78197af00a2f02845d528'.b]]; Marshal.load(Marshal.dump(a)) == a }
check('binary pair') { a = ['b31d47773a0a753b043fedeee646e1cd67624c27829eb14aee279f7ae8b5c89d'.b, ['b31d47773a0a753b043fedeee646e1cd67624c27829eb14aee279f7ae8b5c89d'.b]]; Marshal.load(Marshal.dump(a)) == a }
check('binary deep') { a = ['6a24880b08919eb212501a007e31e40ecae89310af31958b4a10ad0725827b0f'.b, ['6a24880b08919eb212501a007e31e40ecae89310af31958b4a10ad0725827b0f'.b]]; Marshal.load(Marshal.dump(a)) == a }
check('binary frozen') { a = ['16125e4c93dd84bc0b559d7c3b118de60b57be6e5de8a6ccdc568a70b5d97fd1'.b, ['16125e4c93dd84bc0b559d7c3b118de60b57be6e5de8a6ccdc568a70b5d97fd1'.b]]; Marshal.load(Marshal.dump(a)) == a }
check('binary copy') { a = ['4beb05af1fedf36d1540c8bea5202274eb549a30863dce2b31864878bc35e983'.b, ['4beb05af1fedf36d1540c8bea5202274eb549a30863dce2b31864878bc35e983'.b]]; Marshal.load(Marshal.dump(a)) == a }
check('binary list') { a = ['db9a6758dfdbbe873240a9ca5f82aa280ea8a3ab0e5e1876a82600fd4f0d9e7c'.b, ['db9a6758dfdbbe873240a9ca5f82aa280ea8a3ab0e5e1876a82600fd4f0d9e7c'.b]]; Marshal.load(Marshal.dump(a)) == a }
check('binary wrap') { a = ['2143ad5b63d7ff01c0a2ca17920e7ee697c7596f3c375261319a90d6d241ebfa'.b, ['2143ad5b63d7ff01c0a2ca17920e7ee697c7596f3c375261319a90d6d241ebfa'.b]]; Marshal.load(Marshal.dump(a)) == a }
check('binary mixed') { a = ['f4cde1b6061a2b18dc05fbe09328e35276c222deaee7bbcf9f7b70576c1c2f34'.b, ['f4cde1b6061a2b18dc05fbe09328e35276c222deaee7bbcf9f7b70576c1c2f34'.b]]; Marshal.load(Marshal.dump(a)) == a }
check('binary twice') { a = ['007c3465e7633a5d9a35f1e7968441a02faf4e2778e7d6b458ee076b4c87f9c5'.b, ['007c3465e7633a5d9a35f1e7968441a02faf4e2778e7d6b458ee076b4c87f9c5'.b]]; Marshal.load(Marshal.dump(a)) == a }
check('values') { loaded[1][19_999].code == 19_999 % 400 && loaded[1][19_999].parameters[3] == '19999' }

# Cycles, user-defined dump formats, and compat loaders (Rational, Complex).
a = []; h = { self: nil }; a << a << h; h[:self] = h; h[:list] = a
custom = Custom.new('payload'); legacy = Legacy.new("\x00\x01raw".b)
mixed = [a, h, custom, legacy, Rational(3, 7), Complex(1, 2), custom, legacy, 1.5, :sym, 2**70]
m = Marshal.load(Marshal.dump(mixed))
check('array cycle') { m[0][0].equal?(m[0]) && m[0][1].equal?(m[1]) }
check('hash cycle') { m[1][:self].equal?(m[1]) && m[1][:list].equal?(m[0]) }
check('marshal_load') { m[2].value == 'payload' && m[6].equal?(m[2]) }
check('_load') { m[3].bytes == "\x00\x01raw".b && m[7].equal?(m[3]) }
check('compat') { m[4] == Rational(3, 7) && m[5] == Complex(1, 2) }
check('plain') { m[8] == 1.5 && m[9] == :sym && m[10] == 2**70 }

# Class and ivar-name lookups are cached per load: several classes and ivar
# names, Structs, subclasses of core types, and string encodings all still
# come back as dumped.
Pair = Struct.new(:left, :right)
class TaggedArray < Array; end
class TaggedString < String; end
class Other; attr_accessor :code, :extra; end
o = Other.new; o.code = 7; o.extra = 'x'
strings = ['plain ascii', "utf8 café", 'sjis'.encode('Shift_JIS'), "bin\xff".b, 'ascii'.encode('US-ASCII')]
tagged = TaggedArray.new([1, 2]); tstr = TaggedString.new('tag')
c = Marshal.load(Marshal.dump([Command.new(1, 2, []), o, Command.new(3, 4, [o]), Pair.new(1, o),
                               tagged, tstr, *strings, Pair.new(2, 3), Other.new]))
check('ivars per class') { c[0].code == 1 && c[0].indent == 2 && c[1].code == 7 && c[1].extra == 'x' && c[2].parameters[0].equal?(c[1]) }
check('struct') { c[3].is_a?(Pair) && c[3].right.equal?(c[1]) && c[11] == Pair.new(2, 3) }
check('subclasses') { c[4].instance_of?(TaggedArray) && c[4] == [1, 2] && c[5].instance_of?(TaggedString) && c[5] == 'tag' }
check('encodings') { c[6, 5].map(&:encoding) == strings.map(&:encoding) && c[6, 5] == strings }
check('no ivars') { c[12].instance_of?(Other) && c[12].instance_variables.empty? }

# The proc form sees every object, as mkxp's load_data wrapper relies on it.
seen = 0
p_loaded = Marshal.load(Marshal.dump([first, rows.first(100)]), proc { |o| seen += 1; o })
check('proc') { seen > 300 && p_loaded[1][1].parameters[2].equal?(p_loaded[0]) }

# Damaged data still raises instead of reading past the table.
check('bad link') do
  begin
    Marshal.load("\x04\b[\x06@\x06".b); false
  rescue ArgumentError => e
    e.message.include?('unlinked')
  end
end

# A map-sized graph: a few hundred thousand objects load the same way twice,
# with a garbage collection while the second one is half built.
big = (0...300_000).map { |i| Command.new(505, 0, [i & 1 == 0 ? shared : first]) }
bytes = Marshal.dump(big)
one = Marshal.load(bytes)
calls = 0
two = Marshal.load(bytes, proc { |o| GC.start if (calls += 1) == 400_000; o })
check('map-sized') { one.size == 300_000 && Marshal.dump(two) == bytes }
puts 'Marshal.load link table checks passed'
