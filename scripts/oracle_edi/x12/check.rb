# X12 810 oracle of make oracle (ADR 0006 decision 17): stupidedi's 004010 IN810 standard (segment order, loops, mandatory segments and elements) and its
# envelope editor (ISA/GS/ST/SE/GE/IEA values, counts, control numbers). Prints OK or the first problems per file.
require "stupidedi"
require_relative "in810_004010"

config = Stupidedi::Config.contrib
config.transaction_set.customize do |x|
  x.register("004010", "IN", "810") { Stupidedi::TransactionSets::FortyTen::Standards::IN810_FULL }
  # 005010: the same transaction set (erpl_edi writes the same segments; only the envelope differs)
  x.register("005010", "IN", "810") { Stupidedi::TransactionSets::FortyTen::Standards::IN810_FULL }
end
config.functional_group.customize do |x|
  x.register("005010") { Stupidedi::Versions::FiftyTen::FunctionalGroupDef }
end
config.editor.tap do |c|
  c.register(Stupidedi::Interchanges::FourOhOne::InterchangeDef) { Stupidedi::Editor::FiveOhOneEd }
  c.register(Stupidedi::Interchanges::FiveOhOne::InterchangeDef) { Stupidedi::Editor::FiveOhOneEd }
  # No group editor for 005010: stupidedi's FiftyTenEd is written for HIPAA guides (it reads ST03 unconditionally and
  # navigates by their loops) and raises on a plain 810. 005010 files get the parse, the 810 table, the element
  # lengths and the interchange editor; the GS/ST/SE checks run for 004010.
end

def invalid_nodes(zipper, out)
  node = zipper.node
  if node.respond_to?(:invalid?) && node.invalid?
    out << "#{node.respond_to?(:id) ? node.id : node.class}: #{node.respond_to?(:reason) ? node.reason : 'invalid'}"
  end
  %i[too_long? too_short?].each do |m|
    out << "#{node.definition.id rescue node.class}: #{m.to_s.chomp('?').tr('_', ' ')} (#{node.to_s.strip[0, 40]})" if node.respond_to?(m) && node.send(m)
  end
  return if zipper.leaf?
  child = zipper.down
  loop do
    invalid_nodes(child, out)
    break if child.last?
    child = child.next
  end
rescue StandardError => e
  out << "walk: #{e.message}"
end


# Element lengths from stupidedi's 004010 element dictionary (the parse does not check them): AN/ID count characters,
# R and Nn count digits only (sign and decimal point do not count, as X12 says).
def length_problems(text)
  sep, comp, term = text[3], text[104], text[105]
  out = []
  text.split(term).map(&:strip).reject(&:empty?).each_with_index do |seg, i|
    parts = seg.split(sep, -1)
    tag = parts.shift
    next if %w[ISA GS GE IEA].include?(tag)
    defn = Stupidedi::Versions::FortyTen::SegmentDefs.const_get(tag) rescue next
    parts.each_with_index do |value, k|
      next if value.empty?
      use = defn.element_uses[k] or (out << "#{tag}#{format('%02d', k + 1)}: no such element"; next)
      e = use.definition
      next unless e.respond_to?(:max_length)
      kind = e.class.name.split("::").last
      n = %w[R Nn N0 N1 N2 N3 N4].include?(kind) || kind.start_with?("N") ? value.count("0-9") : value.length
      if n > e.max_length || n < e.min_length
        out << "#{tag}#{format('%02d', k + 1)} (#{e.id}, #{kind} #{e.min_length}/#{e.max_length}): '#{value[0, 30]}' has #{n}"
      end
    end
  end
  out
end

# Mandatory segments of the 810 (BIG, TDS): stupidedi's parse does not enforce requirements.
def mandatory_problems(text)
  term = text[105]
  tags = text.split(term).map { |x| x.strip.split(text[3], 2).first }
  %w[BIG TDS].reject { |t| tags.include?(t) }.map { |t| "#{t}: mandatory segment missing" }
end

def check(path, config)
  parser = Stupidedi::Parser.build(config)
  parser, result = parser.read(Stupidedi::Reader.build(File.read(path)))
  problems = []
  text = File.read(path)
  problems.concat(length_problems(text))
  problems.concat(mandatory_problems(text))
  problems << "fatal: #{result.explain { |x| x.inspect }}" if result.fatal?
  parser.zipper.tap { |z| invalid_nodes(z.root, problems) } if parser.respond_to?(:zipper)
  critique = Stupidedi::Editor::TransmissionEd.new(config, Time.now).critique(parser).results
  critique.each do |r|
    next unless r.respond_to?(:error?) && r.error?
    # ISA02 / ISA04 are ten spaces when ISA01 / ISA03 is 00 (no authorisation / security information): the standard
    # form, which stupidedi's editor reads as blank (TA105 codes 011 and 013). Nothing else is excused.
    next if r.is_a?(Stupidedi::Editor::TA105) && %w[011 013].include?(r.code)
    problems << "#{r.class.name.split('::').last} #{r.code} #{r.reason}"
  end
  problems
end

bad = 0
ARGV.each do |path|
  problems = begin
    check(path, config)
  rescue StandardError => e # the oracle failing on a file is that file's failure, never a pass
    ["oracle error: #{e.class}: #{e.message.lines.first&.strip}"]
  end
  if problems.empty?
    puts "OK #{path}"
  else
    bad += 1
    puts "FAIL #{path}: #{problems.first(4).join(' | ')}"
  end
end
exit(bad.zero? ? 0 : 1)
