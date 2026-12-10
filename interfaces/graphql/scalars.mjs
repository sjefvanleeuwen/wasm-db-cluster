import { GraphQLScalarType } from 'graphql';

const wireTag = '$raftdb.scalar/v1';
const maxRevision = BigInt(Number.MAX_SAFE_INTEGER);

function dateValid(value) {
  if (!/^\d{4}-\d{2}-\d{2}$/.test(value) || value.startsWith('0000-')) return false;
  const parsed = new Date(value + 'T00:00:00Z');
  return Number.isFinite(parsed.getTime()) && parsed.toISOString().slice(0, 10) === value;
}

const timeValid = value => /^(?:[01]\d|2[0-3]):[0-5]\d:[0-5]\d(?:\.\d{1,9})?$/.test(value);
const instantValid = value => value[10] === 'T' && value.endsWith('Z') &&
  dateValid(value.slice(0, 10)) && timeValid(value.slice(11, -1));
const integerValid = value => /^(?:0|-?[1-9]\d{0,127})$/.test(value);
const decimalValid = value => {
  const match = /^-?(0|[1-9]\d*)(?:\.(\d{1,64}))?$/.exec(value);
  return match && match[1].length + (match[2]?.length ?? 0) <= 128;
};
const bytesValid = value => {
  if (value.length > 5464) return false;
  const bytes = Buffer.from(value, 'base64');
  return bytes.length <= 4096 && bytes.toString('base64') === value;
};
const zoneValid = value => value.length <= 128 && /^(?:[a-z0-9][a-z0-9_+-]*\/)*[a-z0-9][a-z0-9_+-]*$/i.test(value);

function stringScalar(name, description, valid) {
  const parse = value => {
    if (typeof value !== 'string' || value !== value.trim() || !valid(value)) {
      throw new TypeError(`Invalid ${name} value`);
    }
    return value;
  };
  return new GraphQLScalarType({ name, description, serialize: parse, parseValue: parse });
}

export const scalarByType = {
  date: stringScalar('LocalDate', 'Gregorian calendar date in YYYY-MM-DD format.', dateValid),
  time: stringScalar('LocalTime', 'Local time with up to nine fractional digits.', timeValid),
  instant: stringScalar('Instant', 'UTC instant with up to nine fractional digits.', instantValid),
  bigint: stringScalar('BigInt', 'Exact signed integer encoded as a string.', integerValid),
  decimal: stringScalar('Decimal', 'Exact decimal encoded as a string with its original scale.', decimalValid),
  bytes: stringScalar('Bytes', 'Canonical padded Base64.', bytesValid),
  zone: stringScalar('Zone', 'Named time zone. Rule versions are supplied separately.', zoneValid),
  integer: new GraphQLScalarType({
    name: 'SafeInteger',
    description: 'Signed JSON integer within the exact 53-bit range.',
    serialize: checkedInteger,
    parseValue: checkedInteger,
  }),
};

function checkedInteger(value) {
  if (!Number.isSafeInteger(value)) throw new TypeError('Invalid SafeInteger value');
  return value;
}

export const Revision = stringScalar(
  'Revision', 'Raft recording revision encoded as a decimal string.',
  value => /^(0|[1-9]\d{0,15})$/.test(value) && BigInt(value) <= maxRevision,
);
export const ValidTime = stringScalar(
  'ValidTime', 'UTC business time on the database millisecond axis.',
  value => instantValid(value) && (!value.includes('.') || /^\d{1,3}Z$/.test(value.split('.')[1])),
);

export function decodeScalar(type, value) {
  if (value == null || !Object.hasOwn(scalarByType, type) || type === 'integer') return value;
  const payload = value[wireTag];
  if (!payload || payload.type !== type || Object.keys(value).length !== 1 ||
      Object.keys(payload).length !== 2) throw new TypeError('Invalid typed value from RaftDB');
  return payload.value;
}

export function encodeScalar(type, value) {
  if (value == null || !Object.hasOwn(scalarByType, type) || type === 'integer') return value;
  return { [wireTag]: { type, value: scalarByType[type].parseValue(value) } };
}
