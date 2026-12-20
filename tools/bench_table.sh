#!/bin/sh
# The tables of a benchmark result (tools/bench.sh): per policy, the buggy
# variants found within the schedules and the median first failing seed
# (a miss counts as schedules + 1); per engine, the variants of its kind
# reported; and every failure or report on a variant of kind none.
#   tools/bench_table.sh bench/results/DATE.jsonl
set -u
exec ruby -rjson -e '
rows = File.readlines(ARGV[0]).map { |l| JSON.parse(l) }
bugs = rows.reject { |r| r["kind"] == "none" }
ok = rows.select { |r| r["kind"] == "none" }
pols = rows.first.keys - %w[problem variant kind schedules tsan lockorder atomicity]
puts "| policy | found | median first seed |"
puts "|---|---|---|"
pols.each do |p|
  firsts = bugs.map { |r| r[p]["first"] || r["schedules"] + 1 }.sort
  found = bugs.count { |r| r[p]["first"] }
  puts "| #{p} | #{found} of #{bugs.size} | #{firsts.empty? ? "-" : firsts[firsts.size / 2]} |"
end
puts
puts "| engine | kind | reported |"
puts "|---|---|---|"
{ "tsan" => %w[race atomicity], "lockorder" => %w[deadlock], "atomicity" => %w[atomicity] }.each do |e, kinds|
  of = bugs.select { |r| kinds.include?(r["kind"]) }
  puts "| #{e} | #{kinds.join(", ")} | #{of.count { |r| r[e] > 0 }} of #{of.size} |"
end
fp = ok.select { |r| r["tsan"] + r["lockorder"] + r["atomicity"] > 0 || pols.any? { |p| r[p]["fails"] > 0 } }
puts
puts "kind none: #{ok.size} variants, #{fp.size} reported or failed#{fp.empty? ? "" : ": " + fp.map { |r| r["variant"] }.join(", ")}"
' "$1"
