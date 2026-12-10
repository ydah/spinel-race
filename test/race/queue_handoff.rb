# A producer fills an object and hands it over a Queue: no race.
class Job
  def initialize(input)
    @input = input
    @output = 0
  end

  def run
    @output = @input * 2
  end

  def output
    @output
  end
end

q = Queue.new
done = Queue.new
worker = Thread.new do
  job = q.pop
  job.run
  done << job
end
q << Job.new(21)
r = done.pop
worker.join
puts r.output
