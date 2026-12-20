# kind: none
# each thread's state in Thread.current.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

vs = THREADS.times.map do |i|
  Thread.new do
    Thread.current[:n] = i
    noise
    Thread.current[:n]
  end
end.map(&:value)
raise "values #{vs.inspect}" if vs != (0...THREADS).to_a
