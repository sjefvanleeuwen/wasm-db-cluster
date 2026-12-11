#!/usr/bin/env ruby
# Parse the workflow and reject duplicate YAML mapping keys before Actions uses it.
require "psych"

def validate_node(node)
  return unless node

  if node.is_a?(Psych::Nodes::Mapping)
    keys = {}
    node.children.each_slice(2) do |key_node, value_node|
      key = key_node.respond_to?(:value) ? key_node.value : key_node.to_s
      raise "duplicate YAML mapping key: #{key}" if keys.key?(key)

      keys[key] = true
      validate_node(value_node)
    end
  elsif node.respond_to?(:children) && node.children
    node.children.each { |child| validate_node(child) }
  end
end

path = ARGV.fetch(0)
document = Psych.parse_file(path)
raise "empty YAML document: #{path}" unless document&.root

validate_node(document.root)
puts "Workflow YAML parses without duplicate mapping keys."
