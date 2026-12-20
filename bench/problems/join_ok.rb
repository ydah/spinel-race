# kind: none
# each thread writes its own slot; main reads after join.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

out = Array.new(THREADS, 0)
THREADS.times.map { |i| Thread.new { noise; out[i] = i + 1 } }.each(&:join)
raise "missing #{out.inspect}" if out.include?(0)
