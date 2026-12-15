#define JSOX_PARSER_SOURCE
#define JSOX_PARSER_MAIN_SOURCE
#include <stdhdrs.h>
#define DEADSTART_ROOT_OPTION_THING
#include <deadstart.h>

#include <jsox_parser.h>

#include "jsox.h"


//#define DEBUG_PARSING
//#define DEBUG_ARRAY_TYPE
//#define DEBUG_CHARACTER_PARSING
//#define DEBUG_CLASS_STATES
//#define DEBUG_STRING_LENGTH

/*
Code Point	Name	Abbreviation	Usage
U+200C	ZERO WIDTH NON-JOINER	<ZWNJ>	IdentifierPart
U+200D	ZERO WIDTH JOINER	<ZWJ>	IdentifierPart
U+FEFF	ZERO WIDTH NO-BREAK SPACE	<ZWNBSP>	WhiteSpace
*/

/*
ID_Start       XID_Start        Uppercase letters, lowercase letters, titlecase letters, modifier letters
                                , other letters, letter numbers, stability extensions
ID_Continue    XID_Continue     All of the above, plus nonspacing marks, spacing combining marks, decimal numbers
                                , connector punctuations, stability extensions.
                                These are also known simply as Identifier Characters, since they are a superset of
                                the ID_Start. The set of ID_Start characters minus the ID_Continue characters are
                                known as ID_Only_Continue characters.
*/

#ifdef __cplusplus
SACK_NAMESPACE namespace network { namespace jsox {
#endif

// %c prints only the low byte of a TEXTRUNE; this renders the code point as
// UTF-8 into the parse state so error messages can print it with %s.
static const char *jsox_runeText( struct jsox_parse_state *state, TEXTRUNE c ) {
	int len = ConvertToUTF8( state->runeText, c );
	state->runeText[len] = 0;
	return state->runeText;
}

// Line bookkeeping for a character that has just been taken (next points past it).
// CR, LF, LS and PS each end a line; a CR directly followed by LF counts once, at
// the LF.  Column resets to 0 so the next character, which is counted as it is
// taken, lands on column 1.
static void jsox_countLine( struct jsox_parse_state *state, TEXTRUNE c, CTEXTSTR next, CTEXTSTR end ) {
	if( c == '\r' ) {
		if( next < end && next[0] == '\n' ) return;
	}
	else if( c != '\n' && c != 0x2028 && c != 0x2029 ) return;
	state->line++;
	state->col = 0;
}

PLIST knownArrayTypeNames;
static void registerKnownArrayTypeNames(void) {
	AddLink( &knownArrayTypeNames, "ab" );
	AddLink( &knownArrayTypeNames, "u8" );
	AddLink( &knownArrayTypeNames, "cu8" );
	AddLink( &knownArrayTypeNames, "s8" );
	AddLink( &knownArrayTypeNames, "u16" );
	AddLink( &knownArrayTypeNames, "s16" );
	AddLink( &knownArrayTypeNames, "u32" );
	AddLink( &knownArrayTypeNames, "s32" );
	AddLink( &knownArrayTypeNames, "u64" );
	AddLink( &knownArrayTypeNames, "s64" );
	AddLink( &knownArrayTypeNames, "f32" );
	AddLink( &knownArrayTypeNames, "f64" );
	AddLink( &knownArrayTypeNames, "ref" );
}



// defined with the rest of the class name index, below
static void jsox_class_index_reset( struct jsox_parse_state *state );

static void jsox_state_init( struct jsox_parse_state *state )
{
	PPLIST ppList;
	PPLINKQUEUE ppQueue;
	PPLINKSTACK ppStack;
	state->elements = GetFromSet( PDATALIST, &jxpsd.dataLists );
	if( !state->elements[0] ) state->elements[0] = (PDATALIST)DequeLinkNL( &jxpsd.elementDataLists );
	if( !state->elements[0] ) state->elements[0] = CreateDataList( sizeof( state->val ) );
	
	ppStack = GetFromSet( PLINKSTACK, &jxpsd.linkStacks );
	if( !ppStack[0] ) ppStack[0] = CreateLinkStack();
	state->outBuffers = ppStack;
	state->outBuffers[0]->Top = 0;

	ppQueue = GetFromSet( PLINKQUEUE, &jxpsd.linkQueues );
	if( !ppQueue[0] ) ppQueue[0] = CreateLinkQueue();
	state->inBuffers = ppQueue;// CreateLinkQueue();
	state->inBuffers[0]->Top = 0;
	state->inBuffers[0]->Bottom = 0;

	ppQueue = GetFromSet( PLINKQUEUE, &jxpsd.linkQueues );
	if( !ppQueue[0] ) ppQueue[0] = CreateLinkQueue();
	state->outQueue = ppQueue;// CreateLinkQueue();
	state->outQueue[0]->Top = 0;
	state->outQueue[0]->Bottom = 0;

	ppList = GetFromSet( PLIST, &jxpsd.listSet );
	if( ppList[0] ) ppList[0]->Cnt = 0;
	state->outValBuffers = ppList;

	if( state->classes ){
		INDEX idx;
		PJSOX_CLASS cls;
		LIST_FORALL( state->classes, idx, PJSOX_CLASS, cls ) {
			DeleteFromSet( JSOX_CLASS, &state->classPool, cls );
			SetLink( &state->classes, idx, NULL );
		}
	}
	DeleteList( &state->classes );
	jsox_class_index_reset( state );
	state->line = 1;
	state->col = 0; // counted as each character is taken; the first lands on 1
	state->n = 0; // character index;
	state->word = JSOX_WORD_POS_RESET;
	state->status = TRUE;
	state->negative = FALSE;

	state->current_class = NULL;
	state->current_class_item = 0;
	state->arrayType = -1;
#ifdef DEBUG_ARRAY_TYPE
	lprintf( "Init arrayType to -1");
#endif

	state->context_stack = GetFromSet( PLINKSTACK, &jxpsd.linkStacks );// NULL;
	if( state->context_stack[0] ) state->context_stack[0]->Top = 0;
	//state->first_token = TRUE;
	state->context = GetFromSet( JSOX_PARSE_CONTEXT, &state->parseContexts );
	state->parse_context = JSOX_CONTEXT_UNKNOWN;
	state->comment = 0;
	state->completed = FALSE;
	//state->mOut = msg;// = NewArray( char, msglen );
	//state->msg_input = (char const *)msg;

	state->val.value_type = JSOX_VALUE_UNSET;
	state->val.contains = NULL;
	state->val._contains = NULL;
	state->val.name = NULL;
	state->val.string = NULL;

	state->complete_at_end = FALSE;
	state->gatheringString = FALSE;
	state->gatheringNumber = FALSE;
	// The string gatherer's own state, which has to live across a write() that splits
	// a string.  A state fresh from the pool kept whatever the last parse left here, so
	// a document that ended part-way through an escape poisoned the next one: a plain
	// "\n\r" came back as the fault "parsing hex of \x".  Nothing showed
	// it while a finished parse state was never returned to the pool, since every parse
	// then got untouched memory.
	state->escape = FALSE;
	state->cr_escaped = FALSE;
	state->unicodeWide = FALSE;
	state->stringUnicode = FALSE;
	state->stringHex = FALSE;
	state->hex_char = 0;
	state->hex_char_len = 0;

	state->val.bNameIsComplex = FALSE;
	state->gatheringComplexName = FALSE;
	state->nameIsComplex = FALSE;
	state->complexNameDepth = 0;
	state->complexNameQuote = 0;
	state->complexNameEscape = FALSE;
	state->complexNameComment = 0;

	state->pvtError = NULL;
}

/* I guess this is a good parser */
struct jsox_parse_state * jsox_begin_parse( void )
{
	if( !jxpsd.initialized ) {
		InitializeCriticalSec( &jxpsd.cs_states );
		jxpsd.initialized = TRUE;
	}
	EnterCriticalSec( &jxpsd.cs_states  );
	struct jsox_parse_state *state = GetFromSet( JSOX_PARSE_STATE, &jxpsd.parseStates );//New( struct json_parse_state );
	jsox_state_init( state );
	LeaveCriticalSec( &jxpsd.cs_states  );
	return state;
}


// ---- the class name index -------------------------------------------------------
//
// Two problems lived in the three copies of this lookup that used to be written inline
// at the call sites as
//    LIST_FORALL( state->classes, idx, PJSOX_CLASS, cls )
//        if( memcmp( cls->name, val.className, val.classNameLen ) == 0 ) break;
//
// First, it compared only as many bytes as the name being looked up has and never
// consulted cls->nameLen (stored, but used nowhere), so a longer registered name matched
// any prefix of itself: with 'AB' defined, a reference to 'A' found 'AB', and
// 'AB{x,y}A{p}' took p as AB's x instead of defining a second class.  It also read
// classNameLen bytes out of cls->name however long that name really was.  The length is
// compared first now, the way the typed-array name lookup further down already did it.
//
// Second, it was a scan, run once per 'Name{...}' in the document, so a document of N
// definitions cost O(N^2): 16,000 definitions took 240ms, 32,000 968ms and 64,000
// (565KB) 3875ms, which let one message hold the thread for seconds.  The names go in a
// hash table as they are defined, so the lookup no longer grows with the class count.
#define JSOX_CLASS_INDEX_DELETED ((PJSOX_CLASS)(uintptr_t)1)
#define JSOX_CLASS_INDEX_MIN 16

static size_t jsox_class_hash( const char *name, size_t nameLen ) {
	// FNV-1a; names are short, and only their bytes are available -- they are not
	// NUL terminated, they point into the parse buffers.
	size_t n;
	uint32_t h = 2166136261u;
	for( n = 0; n < nameLen; n++ ) {
		h ^= (uint8_t)name[n];
		h *= 16777619u;
	}
	return (size_t)h;
}

static void jsox_class_index_place( PJSOX_CLASS *table, size_t size, PJSOX_CLASS cls ) {
	// only ever called with a name that is not in the table already
	size_t mask = size - 1;
	size_t i = jsox_class_hash( cls->name, cls->nameLen ) & mask;
	while( table[i] && table[i] != JSOX_CLASS_INDEX_DELETED )
		i = ( i + 1 ) & mask;
	table[i] = cls;
}

static void jsox_class_index_grow( struct jsox_parse_state *state ) {
	size_t newSize = JSOX_CLASS_INDEX_MIN;
	size_t n;
	PJSOX_CLASS *table;
	// Size from the live entries, and leave the new table at most a quarter full: the
	// add below grows at half full, so a quarter leaves room for the live count to
	// double before the next rehash, which is what makes the rehashing amortize away.
	// (Sizing to exactly the grow threshold instead made every single insert rehash --
	// slower than the scan it replaced.)
	while( newSize < ( state->classIndexLive + 1 ) * 4 ) newSize *= 2;
	table = (PJSOX_CLASS*)Allocate( newSize * sizeof( PJSOX_CLASS ) );
	MemSet( table, 0, newSize * sizeof( PJSOX_CLASS ) );
	for( n = 0; n < state->classIndexSize; n++ ) {
		PJSOX_CLASS cls = state->classIndex[n];
		if( cls && cls != JSOX_CLASS_INDEX_DELETED )
			jsox_class_index_place( table, newSize, cls );
	}
	if( state->classIndex ) Release( state->classIndex );
	state->classIndex = table;
	state->classIndexSize = newSize;
	state->classIndexUsed = state->classIndexLive;   // the rehash dropped the tombstones
}

static void jsox_class_index_add( struct jsox_parse_state *state, PJSOX_CLASS cls ) {
	// grow at half full, counting tombstones, so a probe always meets a NULL slot
	if( !state->classIndexSize
	 || ( state->classIndexUsed + 1 ) * 2 >= state->classIndexSize )
		jsox_class_index_grow( state );
	jsox_class_index_place( state->classIndex, state->classIndexSize, cls );
	state->classIndexUsed++;
	state->classIndexLive++;
}

static void jsox_class_index_drop( struct jsox_parse_state *state, PJSOX_CLASS cls ) {
	size_t mask, i;
	if( !state->classIndexSize ) return;
	mask = state->classIndexSize - 1;
	i = jsox_class_hash( cls->name, cls->nameLen ) & mask;
	while( state->classIndex[i] ) {
		if( state->classIndex[i] == cls ) {
			// a tombstone, not NULL: a NULL here would cut short the probe of any
			// name that collided with this one and landed further along.  It still
			// counts in classIndexUsed, and the next rehash is what reclaims it.
			state->classIndex[i] = JSOX_CLASS_INDEX_DELETED;
			state->classIndexLive--;
			return;
		}
		i = ( i + 1 ) & mask;
	}
}

static void jsox_class_index_reset( struct jsox_parse_state *state ) {
	if( state->classIndex ) Release( state->classIndex );
	state->classIndex = NULL;
	state->classIndexSize = 0;
	state->classIndexUsed = 0;
	state->classIndexLive = 0;
}

// Find a class the document has defined, by name.
static PJSOX_CLASS jsox_find_class( struct jsox_parse_state *state, const char *name, size_t nameLen ) {
	size_t mask, i;
	if( !state->classIndexSize ) return NULL;
	mask = state->classIndexSize - 1;
	i = jsox_class_hash( name, nameLen ) & mask;
	while( state->classIndex[i] ) {
		PJSOX_CLASS cls = state->classIndex[i];
		if( cls != JSOX_CLASS_INDEX_DELETED
		 && cls->nameLen == nameLen
		 && memcmp( cls->name, name, nameLen ) == 0 )
			return cls;
		i = ( i + 1 ) & mask;
	}
	return NULL;
}

char *jsox_escape_string_length( const char *string, size_t len, size_t *outlen ) {
	size_t m = 0;
	size_t ch;
	const char *input;
	TEXTSTR output;
	TEXTSTR _output;
	if( !( input = string ) ) return NULL;
	for( ch = 0; ch < len; ch++, input++ ) {
		if( (input[0] == '"' ) || (input[0] == '\\' ) || (input[0] == '`') || (input[0] == '\'') /*|| (input[0] == '\n') || (input[0] == '\t')*/ )
			m++;
	}
	_output = output = NewArray( TEXTCHAR, len+m+1 );
	for( (ch = 0), (input = string); ch < len; ch++, input++ ) {
		if( (input[0] == '"' ) || (input[0] == '\\' ) || (input[0] == '`' )|| (input[0] == '\'' )) {
			(*output++) = '\\';
		}
		(*output++) = input[0];
	}
	(*output) = 0;
	if( outlen ) (*outlen) = output - _output;
	return _output;
}

char *jsox_escape_string( const char *string ) {
	return jsox_escape_string_length( string, strlen( string ), NULL );
}

#undef __GetUtfChar
#undef _zero


#define JSOX_BADUTF8 0xFFFFFFF
#define _2char(result,from) (((*from) += 2),( ( result & 0x1F ) << 6 ) | ( ( result & 0x3f00 )>>8))
#define _zero(result,from)  ((*from)++,JSOX_BADUTF8)
#define _gzero(result,from)  ((*from)++,0)
#define _3char(result,from) ( ((*from) += 3),( ( ( result & 0xF ) << 12 ) | ( ( result & 0x3F00 ) >> 2 ) | ( ( result & 0x3f0000 ) >> 16 )) )

#define _4char(result,from)  ( ((*from) += 4), ( ( ( result & 0x7 ) << 18 )     \
                        | ( ( result & 0x3F00 ) << 4 )   \
                        | ( ( result & 0x3f0000 ) >> 10 )    \
                        | ( ( result & 0x3f000000 ) >> 24 ) ) )

// load 4 bytes in a little endian way; might result in a 8 byte variable, but only 4 are valid.
#define get4Chars(p) ((((TEXTRUNE*) ((uintptr_t)(p) & ~(sizeof(uint32_t)-1)) )[0]  \
                >> (CHAR_BIT*((uintptr_t)(p) & (sizeof(uint32_t)-1))))             \
            | (( ((uintptr_t)(p)) & (sizeof(uint32_t)-1) )                          \
                ? (((TEXTRUNE*) ((uintptr_t)(p) & ~(sizeof(uint32_t)-1)) )[1]      \
                    << (CHAR_BIT*(4-((uintptr_t)(p) & (sizeof(uint32_t)-1)))))     \
                :(TEXTRUNE)0 ))

#define __GetUtfChar( result, from )           ((result = get4Chars(*from)),     \
        ( ( !(result & 0xFF) )    \
          ?_gzero(result,from)   \
      :( ( result & 0x80 )                       \
        ?( ( result & 0xE0 ) == 0xC0 )   \
            ?( ( ( result & 0xC000 ) == 0x8000 ) ?_2char(result,from) : _zero(result,from)  )    \
            :( ( ( result & 0xF0 ) == 0xE0 )                           \
                ?( ( ( ( result & 0xC000 ) == 0x8000 ) && ( ( result & 0xC00000 ) == 0x800000 ) ) ? _3char(result,from) : _zero(result,from)  )   \
                :( ( ( result & 0xF8 ) == 0xF0 )   \
                            ? ( ( ( ( result & 0xC000 ) == 0x8000 ) && ( ( result & 0xC00000 ) == 0x800000 ) && ( ( result & 0xC0000000 ) == 0x80000000 ) )  \
                    ?_4char(result,from):_zero(result,from) )                                                                                                              \
                    :( ( ( result & 0xC0 ) == 0x80 )                                                                                                 \
                     ?_zero(result,from)                                                                                                                       \
                    : ( (*from)++, (result & 0x7F) ) ) ) )                                                                                       \
        : ( (*from)++, (result & 0x7F) ) ) ) )

#define GetUtfChar(x) __GetUtfChar(c,x)

static int gatherStringX(struct jsox_parse_state *state, CTEXTSTR msg, CTEXTSTR *msg_input, size_t msglen, TEXTSTR *pmOut, TEXTRUNE start_c
		//, int literalString
		) {
	char *mOut = (*pmOut);
	// collect a string
	int status = 0;
	size_t n;
	size_t nextN = ( *msg_input ) - msg;
	//int escape;
	//LOGICAL cr_escaped;
	TEXTRUNE c;
	//escape = 0;
	//cr_escaped = FALSE;
	while( ( ( n = nextN ), ( n < msglen ) )
		&& ( ( ( c = GetUtfChar( msg_input ) ) != JSOX_BADUTF8 )
			&& ( status >= 0 ) ) )
	{
		if( (nextN = msg_input[0] - msg ) > msglen ) {
			(msg_input[0]) = msg + n; // restore input position.
			return status;
		}
		(state->col)++;

		if( c == start_c ) {
			if( state->escape ) {
				if( state->cr_escaped ) { state->cr_escaped = FALSE; state->escape = FALSE; status = 1; break; }
				// otherwise, escaped quote, append it.
				if( state->stringHex ) {
					c = state->hex_char;
					state->stringHex = FALSE;
				}
				if( state->stringUnicode ){
					c = state->hex_char;
					state->stringUnicode = FALSE;
				}
				( *mOut++ ) = c; state->escape = FALSE;
				state->val.stringLen = mOut - state->val.string;
			}
			else {
				status = 1;
				break;
			}
		} else if( state->escape ) {
			if( state->unicodeWide ) {
				if( c == '}' ) {
					mOut += ConvertToUTF8(mOut, state->hex_char);
					state->unicodeWide = FALSE;
					state->stringUnicode = FALSE;
					state->escape = FALSE;
					continue;
				}
				state->hex_char *= 16;
				if( c >= '0' && c <= '9' )      state->hex_char += c - '0';
				else if( c >= 'A' && c <= 'F' ) state->hex_char += ( c - 'A' ) + 10;
				else if( c >= 'a' && c <= 'f' ) state->hex_char += ( c - 'a' ) + 10;
				else {
					if( !state->pvtError ) state->pvtError = VarTextCreate();
					vtprintf( state->pvtError, "(escaped character, parsing hex of \\u) fault while parsing; '%s' unexpected at %" _size_f " (near %*.*s[%s]%s)", jsox_runeText( state, c ), n
						, (int)( ( n > 3 ) ? 3 : n ), (int)( ( n > 3 ) ? 3 : n )
						, ( *msg_input ) - ( ( n > 3 ) ? 3 : n )
						, jsox_runeText( state, c )
						, ( *msg_input ) + 1
					);// fault
					status = -1;
					state->unicodeWide = FALSE;
					state->escape = FALSE;
				}
				continue;
			} else if( state->stringHex || state->stringUnicode ) {
				if( state->hex_char_len == 0 && c == '{' ) {
					state->unicodeWide = TRUE;
					continue;
				}
				if( state->hex_char_len < 2 || ( state->stringUnicode && state->hex_char_len < 4 ) ) {
					state->hex_char *= 16;
					if( c >= '0' && c <= '9' )      state->hex_char += c - '0';
					else if( c >= 'A' && c <= 'F' ) state->hex_char += ( c - 'A' ) + 10;
					else if( c >= 'a' && c <= 'f' ) state->hex_char += ( c - 'a' ) + 10;
					else {
						if( !state->pvtError ) state->pvtError = VarTextCreate();
						vtprintf( state->pvtError, "(escaped character, parsing hex of \\u) fault while parsing; '%s' unexpected at %" _size_f " (near %*.*s[%s]%s)", jsox_runeText( state, c ), n
							, (int)( ( n>3 ) ? 3 : n ), (int)( ( n>3 ) ? 3 : n )
							, ( *msg_input ) - ( ( n>3 ) ? 3 : n )
							, jsox_runeText( state, c )
							, ( *msg_input ) + 1
						);// fault
						status = -1;
						state->stringHex = FALSE;
						state->stringUnicode = FALSE;
						state->escape = FALSE;
						continue;
					}
				}
				state->hex_char_len++;
				if( state->stringUnicode ) {
					if( state->hex_char_len == 4 ) {
						mOut += ConvertToUTF8(mOut, state->hex_char);
						state->stringUnicode = FALSE;
						state->escape = FALSE;
					}
				} else if( state->hex_char_len == 2 ) {
					mOut += ConvertToUTF8(mOut, state->hex_char);
					state->stringHex = FALSE;
					state->escape = FALSE;
				}
				continue;
			}
			switch( c ) {
			case '\r':
				// \ CR : a continuation; if LF follows it is counted there
				state->cr_escaped = TRUE;
				jsox_countLine( state, c, *msg_input, msg + msglen );
				continue;
			case '\n':
			case 0x2028: // LS (Line separator)
			case 0x2029: // PS (paragraph separate)
				state->cr_escaped = FALSE;
				jsox_countLine( state, c, *msg_input, msg + msglen );
				// escaped whitespace is nul'ed.
				state->escape = 0;
				continue;
			case '/':
			case '\\':
			case '\'':
			case '"':
			case '`':
				( *mOut++ ) = c;
				break;
			case 't':
				( *mOut++ ) = '\t';
				break;
			case 'b':
				( *mOut++ ) = '\b';
				break;
			case 'n':
				( *mOut++ ) = '\n';
				break;
			case 'r':
				( *mOut++ ) = '\r';
				break;
			case 'f':
				( *mOut++ ) = '\f';
				break;
			case '0':
				( *mOut++ ) = '\0';
				break;
			case 'x':
				state->stringHex = TRUE;
				state->hex_char_len = 0;
				state->hex_char = 0;
				continue;
			case 'u':
				state->stringUnicode = TRUE;
				state->hex_char_len = 0;
				state->hex_char = 0;
				continue;
			default:
				if( state->cr_escaped ) {
					state->cr_escaped = FALSE;
					state->escape = FALSE;
					mOut += ConvertToUTF8(mOut, c);
				} else {
					if( !state->pvtError ) state->pvtError = VarTextCreate();
					vtprintf( state->pvtError, "(escaped character) fault while parsing; '%s' unexpected %" _size_f " (near %*.*s[%s]%s)", jsox_runeText( state, c ), n
						, (int)( ( n>3 ) ? 3 : n ), (int)( ( n>3 ) ? 3 : n )
						, ( *msg_input ) - ( ( n>3 ) ? 3 : n )
						, jsox_runeText( state, c )
						, ( *msg_input ) + 1
					);// fault
					status = -1;
				}
				break;
			}
			state->escape = 0;
		} else if( c == '\\' ) {
			if( state->escape ) {
				(*mOut++) = '\\';
				state->escape = 0;
			}
			else {
				state->escape = 1;
				state->stringHex = 0;
				state->stringUnicode = 0;
			}
		}
		else
		{
			state->cr_escaped = FALSE;
			jsox_countLine( state, c, *msg_input, msg + msglen );
			mOut += ConvertToUTF8( mOut, c );
		}
	}
	if( status ) {
		state->completedString = TRUE;
		(*mOut++) = 0;  // terminate the string.
	}
	(*pmOut) = mOut;
	return status;
}


static int recoverIdent( struct jsox_parse_state *state, struct jsox_output_buffer* output, int cInt );

static int openObject( struct jsox_parse_state *state, struct jsox_output_buffer* output, int c ) {
	enum jsox_parse_context_modes nextMode;
	enum jsox_parse_object_context_modes nextObjectMode = JSOX_OBJECT_CONTEXT_CLASS_NORMAL;
	PJSOX_CLASS cls = NULL;
	INDEX idx;
	//let tmpobj = {};
	if( state->word > JSOX_WORD_POS_RESET && state->word < JSOX_WORD_POS_FIELD ) {
		recoverIdent( state, output, -1 );
		// a value that completed itself has written its nul and set its own length
		if( !state->completedString && ( !( output->pos > state->val.string && output->pos[-1] == 0 ) ) ) {
			state->val.stringLen = output->pos - state->val.string;
		}
	}

	if( state->val.value_type == JSOX_VALUE_STRING ){
		if( state->parse_context == JSOX_CONTEXT_UNKNOWN )
			nextObjectMode = JSOX_OBJECT_CONTEXT_CLASS_FIELD;
		else
			nextObjectMode = JSOX_OBJECT_CONTEXT_CLASS_VALUE;
#ifdef DEBUG_CLASS_STATES
		lprintf( "Setting classname HERE OPenObject:%s", state->val.string );
#endif
		state->val.className = state->val.string;
		state->val.classNameLen = state->val.stringLen;
		state->val.string = NULL;
		state->val.value_type = JSOX_VALUE_UNSET;
		state->word = JSOX_WORD_POS_RESET;
	} else {
#ifdef DEBUG_CLASS_STATES
		lprintf( "Resetting classname HERE OPenObject" );
#endif
		state->val.className = NULL;
		state->val.classNameLen = 0;
		if( state->val.value_type != JSOX_VALUE_UNSET
			&& !( state->val.value_type == JSOX_VALUE_OBJECT && state->val.className )
			) {
			lprintf( "Unhandled value type preceeding object open: %d %s", state->val.value_type, state->val.string );	
		}
	}

	if( state->parse_context == JSOX_CONTEXT_UNKNOWN ) {

		nextMode = JSOX_CONTEXT_OBJECT_FIELD;
		//state->word = JSOX_WORD_POS_FIELD;

		if( state->val.className ) {
#ifdef DEBUG_PARSING
			lprintf( "define class: %*.*s", (int)state->val.stringLen, (int)state->val.stringLen, state->val.className );
#endif
			nextObjectMode = JSOX_OBJECT_CONTEXT_CLASS_FIELD;
			cls = jsox_find_class( state, state->val.className, state->val.classNameLen );

			if( !cls ) {
				cls = GetFromSet( JSOX_CLASS, &state->classPool );
				cls->name = state->val.className;
				// the length belonging to className; stringLen is only incidentally the
				// same here, and the lookup above compares against classNameLen
				cls->nameLen = state->val.classNameLen;
				cls->fields = NULL;
#ifdef DEBUG_CLASS_STATES
				lprintf( "CREATING CLASS: %s", cls->name );
#endif
				AddLink( &state->classes, cls );
				jsox_class_index_add( state, cls );
			} else {
				if( state->allowRedefinition ) {
					struct jsox_class_field* field;
					LIST_FORALL( cls->fields, idx, struct jsox_class_field*, field ) {
						DeleteFromSet( JSOX_CLASS_FIELD, state->class_fields, field );
					}
#ifdef DEBUG_CLASS_STATES
					lprintf( "RESETTING CLASS: %s", cls->name );
#endif
					DeleteList( &cls->fields );
					// now can re-define fields.
				}
				else {
					nextMode = JSOX_CONTEXT_OBJECT_FIELD; // no change to next...
					if( cls )
						// no colons, on comma push value.
						// maybe allow colons for extra values that aren't part of the pre-type
						nextObjectMode = JSOX_OBJECT_CONTEXT_CLASS_VALUE;
					else
						// this is a tagged class for later prototype revival.
						nextObjectMode = JSOX_OBJECT_CONTEXT_CLASS_NORMAL;
				}
			}
		}
		else {
		}
		state->word = JSOX_WORD_POS_RESET;
	} else if( state->parse_context == JSOX_CONTEXT_OBJECT_FIELD ) {
		if( state->val.className ) { // this is a tagged object open.
			if( state->objectContext == JSOX_OBJECT_CONTEXT_CLASS_VALUE ) {
				cls = jsox_find_class( state, state->val.className, state->val.classNameLen );
				// prototype classes don't have to have definitions
				// which the parser needs to know about.
				// but then it's got a className and is just a normal object otherwise.
				nextMode = JSOX_CONTEXT_OBJECT_FIELD; // no change to next...
				if( cls )
					// no colons, on comma push value.
					// maybe allow colons for extra values that aren't part of the pre-type
					nextObjectMode = JSOX_OBJECT_CONTEXT_CLASS_VALUE;
				else
					// this is a tagged class for later prototype revival.
					nextObjectMode = JSOX_OBJECT_CONTEXT_CLASS_NORMAL;
			} else {
				if( !state->pvtError ) state->pvtError = VarTextCreate();
				vtprintf( state->pvtError, "Fault while parsing; object open class field definition : (duplicate colon)" " '%s' at %" _size_f " %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
				state->status = FALSE;
				return FALSE;
			}
		} else {
			nextMode = JSOX_CONTEXT_OBJECT_FIELD;
			nextObjectMode = JSOX_OBJECT_CONTEXT_CLASS_NORMAL;
			// tis is just a simple object value in the field of a class type.
		}
	} else if( state->parse_context == JSOX_CONTEXT_IN_ARRAY
	         || state->parse_context == JSOX_CONTEXT_OBJECT_FIELD_VALUE
	         ) {
		if( state->val.className ) {
			// a string value opening a class makes for having a className
			cls = jsox_find_class( state, state->val.className, state->val.classNameLen );
			// it's ok if it's a class type that's not known internally.  This should be returned to
			// the next assembling layer.
			//if( !cls ) lprintf( "Referenced class %s has not been defined", state->val.string );

			nextObjectMode = JSOX_OBJECT_CONTEXT_CLASS_VALUE;

		}
		else {
		}

		nextMode = JSOX_CONTEXT_OBJECT_FIELD;
	} else if( (state->parse_context == JSOX_CONTEXT_OBJECT_FIELD && state->word == JSOX_WORD_POS_RESET) ) {
		if( !state->pvtError ) state->pvtError = VarTextCreate();
		vtprintf( state->pvtError, "Fault while parsing; getting field name unexpected '%s' at %" _size_f " %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
		state->status = FALSE;
		return FALSE;
	}
	else
		nextMode = JSOX_CONTEXT_OBJECT_FIELD;

	// common code; create new object container layer...
	{
		struct jsox_parse_context *old_context = GetFromSet( JSOX_PARSE_CONTEXT, &state->parseContexts );
#ifdef DEBUG_PARSING
		lprintf( "Begin a new object; previously pushed into elements; but wait until trailing comma or close previously:%d", state->val.value_type );
#endif
		old_context->context = state->parse_context;
		old_context->elements = state->elements;
		old_context->name = state->val.name;
		old_context->nameLen = state->val.nameLen;
		old_context->bNameIsComplex = state->val.bNameIsComplex;
		old_context->className = state->val.className;
		old_context->classNameLen = state->val.classNameLen;
		old_context->current_class = state->current_class;
		old_context->objectContext = state->objectContext;
#ifdef DEBUG_CLASS_STATES
		lprintf( "object Push class: %s %s", state->val.className, state->current_class?state->current_class->name:"");
#endif
		old_context->current_class_item = state->current_class_item;
#ifdef DEBUG_ARRAY_TYPE
		lprintf( "open object save arrayType:%d",state->arrayType );
#endif
		old_context->arrayType = state->arrayType;
		state->arrayType = -1;
		state->current_class = cls;
#ifdef DEBUG_CLASS_STATES
		lprintf( "set current class: %s", cls?cls->name:"<none>" );
#endif
		state->current_class_item = 0;
		EnterCriticalSec( &jxpsd.cs_states );
		state->elements = GetFromSet( PDATALIST, &jxpsd.dataLists );// CreateDataList( sizeof( state->val ) );
		if( !state->elements[0] ) state->elements[0] = (PDATALIST)DequeLinkNL( &jxpsd.elementDataLists );
		LeaveCriticalSec( &jxpsd.cs_states );
		if( !state->elements[0] ) {
			state->elements[0] = CreateDataList( sizeof( state->val ) );
			//lprintf( "CreateDataList3 : %p", state->elements[0] );
		}
		PushLink( state->context_stack, old_context );
		JSOX_RESET_STATE_VAL();
		state->parse_context = nextMode;
		state->objectContext = nextObjectMode;
	}
	return TRUE;
}

#ifdef _MSC_VER
// this is about nLeast being uninitialized.
// LIST_FORALL initilaizes typeIndex.
// knownArrayTypeNames is always NOT NULL.
#  pragma warning( disable: 6001 )
#endif

static LOGICAL openArray( struct jsox_parse_state *state, struct jsox_output_buffer* output, int c ) {
	PJSOX_CLASS cls = NULL;
	int newArrayType = -1;
	if( state->word == JSOX_WORD_POS_FIELD ) {
		if( !state->pvtError ) state->pvtError = VarTextCreate();
		vtprintf( state->pvtError, "Fault while parsing; colon expected after field name %s at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
		state->status = FALSE;
		return FALSE;
        }

	if( state->val.value_type == JSOX_VALUE_STRING ) {
		state->val.className = state->val.string;
#ifdef DEBUG_CLASS_STATES
		lprintf( "SET class: %.*s %zu", (int)state->val.stringLen, state->val.className, state->val.stringLen );
#endif
		state->val.classNameLen = state->val.stringLen;
		state->val.string = NULL;
		state->val.value_type = JSOX_VALUE_UNSET;
		state->word = JSOX_WORD_POS_RESET;
	}
	else {
		if( state->val.value_type != JSOX_VALUE_UNSET ) {
			//lprintf( "Unhandled value type preceeding object open: %d %s", state->val.value_type, state->val.string );
			// just assume it is okay up to this point... macro-tag{} []  is object type before this.
		}
	}

	if( state->val.className ) {
		char *name;
		INDEX typeIndex;// = knownArrayTypeNames.findIndex( type = > (type == = val.string) );
		(*output->pos++) = 0;
#ifdef DEBUG_PARSING
		lprintf( "define typed array:%s", state->val.className );
#endif
		if( !knownArrayTypeNames ) registerKnownArrayTypeNames();
		typeIndex = 0;
		LIST_FORALL( knownArrayTypeNames, typeIndex, char *, name ) {
			int typeLen = name[0] ? name[1] ? name[2] ? name[3] ? 4 : 3 : 2 : 1 : 0;
			if( typeLen == state->val.classNameLen 
				&& memcmp( state->val.className, name, state->val.classNameLen ) == 0 )
				break;
		}
		if( typeIndex < 13 ) {
			state->word = JSOX_WORD_POS_FIELD;
			newArrayType = (int)typeIndex;
#ifdef DEBUG_PARSING
			lprintf( "setup array type... %zu", typeIndex );
#endif
			// collect the next part as base64 data.
			state->val.string = output->pos;
		}
		else {
			// otherwise, the type name is saved with the array
			// and the higher level processor can fix it.
		}
	} else if( state->parse_context == JSOX_CONTEXT_OBJECT_FIELD ) {
		if( state->objectContext == JSOX_OBJECT_CONTEXT_CLASS_VALUE ) {
		}else {
			if( !state->pvtError ) state->pvtError = VarTextCreate();
			vtprintf( state->pvtError, "Fault while parsing; while getting field name unexpected %s at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
			vtprintf( state->pvtError, "\nError: word state: %d %d", state->parse_context, state->objectContext );
			state->status = FALSE;
			return FALSE;
		}
	}
	{
		struct jsox_parse_context *old_context = GetFromSet( JSOX_PARSE_CONTEXT, &state->parseContexts );
#ifdef DEBUG_PARSING
		lprintf( "Begin a new array; previously pushed into elements; but wait until trailing comma or close previously:%d", state->val.value_type );
#endif
		old_context->context = state->parse_context;
		old_context->elements = state->elements;
		old_context->name = state->val.name;
		old_context->nameLen = state->val.nameLen;
		old_context->bNameIsComplex = state->val.bNameIsComplex;
		old_context->className = state->val.className;
		old_context->classNameLen = state->val.classNameLen;
		old_context->objectContext = state->objectContext;
#ifdef DEBUG_CLASS_STATES
		lprintf( "Push2T class: %s", state->val.className );
#endif
		old_context->current_class = state->current_class;
		old_context->current_class_item = state->current_class_item;
#ifdef DEBUG_ARRAY_TYPE
		lprintf( "open array save arrayType:%d to %d", state->arrayType, newArrayType );
#endif		
		old_context->arrayType = state->arrayType;
		state->current_class = cls;
#ifdef DEBUG_CLASS_STATES
		lprintf( "set current class: %s", cls ? cls->name : "<none>" );
#endif
		state->current_class_item = 0;
		state->arrayType = newArrayType;
		EnterCriticalSec( &jxpsd.cs_states );
		state->elements = GetFromSet( PDATALIST, &jxpsd.dataLists );// CreateDataList( sizeof( state->val ) );
		if( !state->elements[0] ) state->elements[0] = (PDATALIST)DequeLinkNL( &jxpsd.elementDataLists );
		LeaveCriticalSec( &jxpsd.cs_states );
		if( !state->elements[0] ) {
			state->elements[0] = CreateDataList( sizeof( state->val ) );
			//lprintf( "CreateDataList4 : %p", state->elements[0] );
		}
		PushLink( state->context_stack, old_context );

		JSOX_RESET_STATE_VAL();
		state->parse_context = JSOX_CONTEXT_IN_ARRAY;
		state->word = JSOX_WORD_POS_RESET;
	}
	return TRUE;
}
#ifdef _MSC_VER
// restore warning...
#  pragma warning( default: 6001 )
#endif

// The only legal adjacency between two values is a class tag -- `Tag{...}`, `Tag[...]` or
// `Tag"..."` -- where the tag is an identifier or a quoted string, and the thing carrying it
// is a container or a string.  Any other held value (a keyword, a number, a closed
// container) can neither name a class nor carry one.  JSOX_VALUE_EMPTY is the `[,,]`
// placeholder, not a value being held.
static LOGICAL valueCanTagOrBeTagged( enum jsox_value_types value_type ) {
	return value_type == JSOX_VALUE_UNSET
	    || value_type == JSOX_VALUE_STRING
	    || value_type == JSOX_VALUE_EMPTY;
}

static LOGICAL twoValuesNoSeparator( struct jsox_parse_state *state );

// A sign takes the token out of lazy-string territory: once a `-` is accepted the only
// things it can still become are a number, Infinity or NaN -- the sign-binding check in the
// character loop already refuses anything else directly after it.  So a signed token that
// reaches recoverIdent, to be spelled back out as text, is the same fault as `-123x` and
// reports it the same way.  It cannot be a string even in principle: a leading '-' does not
// start an identifier.
//
// sack used to build one anyway, and inconsistently -- `[-Infinit]` kept the sign
// ("-Infinit") because the INFINITY word states emit it, while `[-Na]` and `[-N]` silently
// dropped it because the NAN ones do not.
static LOGICAL signedTokenCannotBeText( struct jsox_parse_state *state, int cInt ) {
	if( !state->pvtError ) state->pvtError = VarTextCreate();
	vtprintf( state->pvtError, "fault while parsing number; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f
	        , jsox_runeText( state, cInt ), state->n, state->line, state->col );
	state->status = FALSE;
	return TRUE;
}

// Characters that end a value without beginning another one; everything else arriving where
// a value is already complete starts a second value.
static LOGICAL isValueTerminator( int cInt ) {
	return cInt == ' ' || cInt == '\t' || cInt == '\r' || cInt == '\n' || cInt == '\v' || cInt == '\f'
	    || cInt == 0xFEFF || cInt == 0x2028 || cInt == 0x2029
	    || cInt == ',' || cInt == '}' || cInt == ']' || cInt == ':';
}

int recoverIdent( struct jsox_parse_state *state, struct jsox_output_buffer* output, int cInt ) {
	if( state->word == JSOX_WORD_POS_FIELD && cInt == ':' ) return 0;
	// A keyword completed and whitespace stepped `word` back to reset, so this character
	// begins a second value -- and a keyword can neither be a class tag nor take one.
	// Without this the value below simply replaced the one already held, silently:
	// `[true false]` came out as the *string* "false", `[8 true]` as ["8\0true"], and
	// `[{} true]` as ["true"].  `word != RESET` is left alone: there the token is still
	// being collected, which is how `[truefalse]` recovers as one identifier.
	if( state->word == JSOX_WORD_POS_RESET
	   && !valueCanTagOrBeTagged( state->val.value_type )
	   && cInt >= 0 && !isValueTerminator( cInt ) ) {
		if( twoValuesNoSeparator( state ) ) return 0;
	}
	if( state->word != JSOX_WORD_POS_RESET ) {
		// a sign is still pending, so this is a partial `-Infinity`/`-NaN` -- see above
		if( state->negative ) {
			if( signedTokenCannotBeText( state, cInt ) ) return 0;
		}
		if( !state->val.string ) {
#ifdef DEBUG_PARSINGs
			lprintf( "Updating string postion?" );
#endif
			state->val.string = output->pos;
		}
		if( state->word == JSOX_WORD_POS_END ) {
			// same rule one step later: the sign has been folded into the value type, so
			// these are a completed *signed* token being continued -- `[-Infinityx]`.  A
			// terminator instead means the value simply ended, which is `[-Infinity]`.
			if( ( state->val.value_type == JSOX_VALUE_NEG_INFINITY
			   || state->val.value_type == JSOX_VALUE_NEG_NAN )
			  && cInt >= 0 && !isValueTerminator( cInt ) ) {
				if( signedTokenCannotBeText( state, cInt ) ) return 0;
			}
			switch( state->val.value_type ) {
			default:
				lprintf( "FAULT: UNEXPECTED VALUE TYPE RECOVERING IDENT:%d", state->val.value_type );
				break;
			case JSOX_VALUE_UNSET:
			case JSOX_VALUE_STRING:
				// this type is already in the right place.
				break;
			case JSOX_VALUE_TRUE:
				(*output->pos++) = 't';
				(*output->pos++) = 'r';
				(*output->pos++) = 'u';
				(*output->pos++) = 'e';
				break;
			case JSOX_VALUE_FALSE:
				(*output->pos++) = 'f';
				(*output->pos++) = 'a';
				(*output->pos++) = 'l';
				(*output->pos++) = 's';
				(*output->pos++) = 'e';
				break;
			case JSOX_VALUE_NULL:
				(*output->pos++) = 'n';
				(*output->pos++) = 'u';
				(*output->pos++) = 'l';
				(*output->pos++) = 'l';
				break;
			case JSOX_VALUE_UNDEFINED:
				(*output->pos++) = 'u';
				(*output->pos++) = 'n';
				(*output->pos++) = 'd';
				(*output->pos++) = 'e';
				(*output->pos++) = 'f';
				(*output->pos++) = 'i';
				(*output->pos++) = 'n';
				(*output->pos++) = 'e';
				(*output->pos++) = 'd';
				break;
			case JSOX_VALUE_NEG_NAN:
				(*output->pos++) = '-';
			case JSOX_VALUE_NAN:
				(*output->pos++) = 'N';
				(*output->pos++) = 'a';
				(*output->pos++) = 'N';
				break;
			case JSOX_VALUE_NEG_INFINITY:
				(*output->pos++) = '-';
			case JSOX_VALUE_INFINITY:
				(*output->pos++) = 'I';
				(*output->pos++) = 'n';
				(*output->pos++) = 'f';
				(*output->pos++) = 'i';
				(*output->pos++) = 'n';
				(*output->pos++) = 'i';
				(*output->pos++) = 't';
				(*output->pos++) = 'y';
				break;
			}
		}
		switch( state->word ) {
		default:
			lprintf( "FAULT: UNEXPECTED VALUE WORD POS RECOVERING IDENT:%d", state->word );
			break;
		case JSOX_WORD_POS_AFTER_FIELD:
		case JSOX_WORD_POS_FIELD:
		case JSOX_WORD_POS_END:  // full text fro before.
			break;
		case JSOX_WORD_POS_TRUE_1:
			(*output->pos++) = 't';
			break;
		case JSOX_WORD_POS_TRUE_2:
			(*output->pos++) = 't';
			(*output->pos++) = 'r';
			break;
		case JSOX_WORD_POS_TRUE_3:
			(*output->pos++) = 't';
			(*output->pos++) = 'r';
			(*output->pos++) = 'u';
			break;
		case JSOX_WORD_POS_FALSE_1: // 11
			(*output->pos++) = 'f';
			break;
		case JSOX_WORD_POS_FALSE_2:
			(*output->pos++) = 'f';
			(*output->pos++) = 'a';
			break;
		case JSOX_WORD_POS_FALSE_3:
			(*output->pos++) = 'f';
			(*output->pos++) = 'a';
			(*output->pos++) = 'l';
			break;
		case JSOX_WORD_POS_FALSE_4:
			(*output->pos++) = 'f';
			(*output->pos++) = 'a';
			(*output->pos++) = 'l';
			(*output->pos++) = 's';
			break;
		case JSOX_WORD_POS_NULL_1: // 21  get u
			(*output->pos++) = 'n';
			break;
		case JSOX_WORD_POS_NULL_2: //  get l
			(*output->pos++) = 'n';
			(*output->pos++) = 'u';
			break;
		case JSOX_WORD_POS_NULL_3: //  get l
			(*output->pos++) = 'n';
			(*output->pos++) = 'u';
			(*output->pos++) = 'l';
			break;
		case JSOX_WORD_POS_UNDEFINED_1:  // 31
			(*output->pos++) = 'u';
			break;
		case JSOX_WORD_POS_UNDEFINED_2:
			(*output->pos++) = 'u';
			(*output->pos++) = 'n';
			break;
		case JSOX_WORD_POS_UNDEFINED_3:
			(*output->pos++) = 'u';
			(*output->pos++) = 'n';
			(*output->pos++) = 'd';
			break;
		case JSOX_WORD_POS_UNDEFINED_4:
			(*output->pos++) = 'u';
			(*output->pos++) = 'n';
			(*output->pos++) = 'd';
			(*output->pos++) = 'e';
			break;
		case JSOX_WORD_POS_UNDEFINED_5:
			(*output->pos++) = 'u';
			(*output->pos++) = 'n';
			(*output->pos++) = 'd';
			(*output->pos++) = 'e';
			(*output->pos++) = 'f';
			break;
		case JSOX_WORD_POS_UNDEFINED_6:
			(*output->pos++) = 'u';
			(*output->pos++) = 'n';
			(*output->pos++) = 'd';
			(*output->pos++) = 'e';
			(*output->pos++) = 'f';
			(*output->pos++) = 'i';
			break;
		case JSOX_WORD_POS_UNDEFINED_7:
			(*output->pos++) = 'u';
			(*output->pos++) = 'n';
			(*output->pos++) = 'd';
			(*output->pos++) = 'e';
			(*output->pos++) = 'f';
			(*output->pos++) = 'i';
			(*output->pos++) = 'n';
			break;
		case JSOX_WORD_POS_UNDEFINED_8:
			(*output->pos++) = 'u';
			(*output->pos++) = 'n';
			(*output->pos++) = 'd';
			(*output->pos++) = 'e';
			(*output->pos++) = 'f';
			(*output->pos++) = 'i';
			(*output->pos++) = 'n';
			(*output->pos++) = 'e';
			break;

		case JSOX_WORD_POS_NAN_1:
			(*output->pos++) = 'N';
			break;
		case JSOX_WORD_POS_NAN_2:
			(*output->pos++) = 'N';
			(*output->pos++) = 'a';
			break;
		case JSOX_WORD_POS_INFINITY_1:
			if( state->negative )
				(*output->pos++) = '-';
			(*output->pos++) = 'I';
			break;
		case JSOX_WORD_POS_INFINITY_2:
			if( state->negative )
				(*output->pos++) = '-';
			(*output->pos++) = 'I';
			(*output->pos++) = 'n';
			break;
		case JSOX_WORD_POS_INFINITY_3:
			if( state->negative )
				(*output->pos++) = '-';
			(*output->pos++) = 'I';
			(*output->pos++) = 'n';
			(*output->pos++) = 'f';
			break;
		case JSOX_WORD_POS_INFINITY_4:
			if( state->negative )
				(*output->pos++) = '-';
			(*output->pos++) = 'I';
			(*output->pos++) = 'n';
			(*output->pos++) = 'f';
			(*output->pos++) = 'i';
			break;
		case JSOX_WORD_POS_INFINITY_5:
			if( state->negative )
				(*output->pos++) = '-';
			(*output->pos++) = 'I';
			(*output->pos++) = 'n';
			(*output->pos++) = 'f';
			(*output->pos++) = 'i';
			(*output->pos++) = 'n';
			break;
		case JSOX_WORD_POS_INFINITY_6:
			if( state->negative )
				(*output->pos++) = '-';
			(*output->pos++) = 'I';
			(*output->pos++) = 'n';
			(*output->pos++) = 'f';
			(*output->pos++) = 'i';
			(*output->pos++) = 'n';
			(*output->pos++) = 'i';
			break;
		case JSOX_WORD_POS_INFINITY_7:
			if( state->negative )
				(*output->pos++) = '-';
			(*output->pos++) = 'I';
			(*output->pos++) = 'n';
			(*output->pos++) = 'f';
			(*output->pos++) = 'i';
			(*output->pos++) = 'n';
			(*output->pos++) = 'i';
			(*output->pos++) = 't';
			break;
		}
	}
#ifdef DEBUG_PARSING
	lprintf( "RECOVER IDENT: TURN INTO FIELD NAME" );
#endif
	state->word = JSOX_WORD_POS_RESET; // but value is not UNSET.
	state->negative = FALSE;
	if( state->val.string && state->val.value_type == JSOX_VALUE_UNSET ) {
		state->val.value_type = JSOX_VALUE_STRING;
		state->completedString = FALSE;
	}

	if( cInt == 123/*'{'*/ )
		openObject( state, output, cInt );
	else if( cInt == 91/*'['*/ )
		openArray( state, output, 0 );
	else if( cInt == 58/*':'*/ ) {
		state->word = JSOX_WORD_POS_RESET; // well.. it is.  It's already a fairly commited value.
		// a value that completed itself -- a number, a BigInt, a date -- has written its
		// nul and set its own length already; measuring again counts that nul
		if( !state->completedString && ( !( output->pos > state->val.string && output->pos[-1] == 0 ) ) ) {
			state->completedString = TRUE;
			state->val.stringLen = output->pos - state->val.string;
		}
#ifdef DEBUG_STRING_LENGTH
			lprintf( "Update stringLen  '%c'  :%zu", cInt?cInt:'?', state->val.stringLen );
#endif
	} else if( cInt == 44/*','*/ ) {
		state->word = JSOX_WORD_POS_RESET; // well.. it is.  It's already a fairly commited value.
		// as above: the nul is not part of the text
		if( !state->completedString && ( !( output->pos > state->val.string && output->pos[-1] == 0 ) ) ) {
			state->completedString = TRUE;
			state->val.stringLen = output->pos - state->val.string;
}
#ifdef DEBUG_STRING_LENGTH
		lprintf( "Update stringLen  '%c'  :%zu", cInt?cInt:'~', state->val.stringLen );
#endif
	} else if( cInt >= 0 ) {
		// ignore white space.
		if( cInt == 32/*' '*/ || cInt == 13 || cInt == 10 || cInt == 9 || cInt == 11/*VT*/ || cInt == 12/*FF*/ || cInt == 0xFEFF || cInt == 0x2028 || cInt == 0x2029 ) {
			state->word = JSOX_WORD_POS_END;
			// as just below: a value that completed itself has already set its length
			if( !state->completedString && ( !( output->pos > state->val.string && output->pos[-1] == 0 ) ) ) {
				state->completedString = TRUE;
				state->val.stringLen = output->pos - state->val.string;
}
#ifdef DEBUG_STRING_LENGTH
			lprintf( "Update stringLen  '%c'  :%zu", cInt, state->val.stringLen );
#endif
			return 0;
		}

		if( cInt == '"' || cInt == '\'' || cInt == '`' ) {
			if( !state->val.string )  state->val.string = output->pos;
			state->val.value_type = JSOX_VALUE_STRING;
			if( !state->val.className ) {
				state->val.className = state->val.string;
				state->val.classNameLen = state->val.stringLen;
				state->val.string = output->pos;
				state->val.stringLen = 0;
				state->gatheringStringFirstChar = cInt;
				state->gatheringString = TRUE;
			}
		}
		else if( cInt == 44/*','*/ || cInt == 125/*'}'*/ || cInt == 93/*']'*/ || cInt == 58/*':'*/ ) {
			if( !state->val.string )  state->val.string = output->pos;
			// A number, BigInt or date puts the delimiter back and completes itself first,
			// writing its nul and setting stringLen; the delimiter is then read again and
			// arrives here with output->pos past that nul.  Measuring again counted it, so
			// every numeric key came through one byte long -- `{1:2}` keyed on "1 " and
			// `map{1:x}` likewise, which no lookup with "1" can ever match.  The same move
			// is made where ']' closes an array; see the note there.
			if( !( output->pos > state->val.string && output->pos[-1] == 0 ) ) {
				state->val.value_type = JSOX_VALUE_STRING;
				state->val.stringLen = output->pos - state->val.string;
			}
			state->word = JSOX_WORD_POS_END;
			// don't add the cInt; but do commit the rest of the string.
			//vtprintf( state->pvtError, "invalid character; unexpected %c at %" _size_f "  %" _size_f ":%" _size_f, cInt, state->n, state->line, state->col );
		} else {
			if( !state->val.string )  state->val.string = output->pos;
			state->val.value_type = JSOX_VALUE_STRING;
			state->word = JSOX_WORD_POS_END;
			if( cInt < 128 ) (*output->pos++) = cInt;
			else output->pos += ConvertToUTF8( output->pos, cInt );
#ifdef DEBUG_PARSING
			lprintf( "Collected .. %d %c  %*.*s", cInt, cInt, (int)( output->pos - state->val.string ), (int)( output->pos - state->val.string ), state->val.string );
#endif
			state->val.stringLen = output->pos - state->val.string;
#ifdef DEBUG_STRING_LENGTH
			lprintf( "Update stringLen  '%c'  :%zu", cInt, state->val.stringLen );
#endif
		}
	}

	return 0;
}

// Two values with nothing between them.  The only legal adjacency is a class tag --
// `Tag{...}`, `Tag[...]`, `Tag"..."` -- where the leading part is an identifier or quoted
// string.  A number or a keyword can be neither: neither can name a class, and neither can
// carry one.  So one of those touching another value, on either side, is always a syntax
// error.  See valueCanTagOrBeTagged() above.
//
// Without this the second value simply overwrote the first, which is silent and wrong in
// both directions: `[1,2 3]` parsed as [1,3] (the 2 replaced), `[8 8]` as [8] (the second
// dropped), and `[true false]` as the *string* "false".
//
// The root is exempt: there is no container there, whitespace separates whole messages,
// and `8 8` is legitimately two of them.
static LOGICAL twoValuesNoSeparator( struct jsox_parse_state *state ) {
	if( state->parse_context == JSOX_CONTEXT_UNKNOWN ) return FALSE;
	if( !state->pvtError ) state->pvtError = VarTextCreate();
	vtprintf( state->pvtError, "fault while parsing; two values with no separator between them at %" _size_f "  %" _size_f ":%" _size_f
	        , state->n, state->line, state->col );
	state->status = FALSE;
	return TRUE;
}

static void pushValue( struct jsox_parse_state *state, PDATALIST *pdl, struct jsox_value_container *val, int line ) {
#define pushValue(a,b,c) pushValue(a,b,c,__LINE__)
#ifdef DEBUG_PARSING
	lprintf( "pushValue:%p %d %d", val->contains, val->value_type, state->arrayType );
	if( val->name )
		lprintf( "push named:%*.*s %d", (int)val->nameLen, (int)val->nameLen, val->name, line );
#endif
	if( val->value_type == JSOX_VALUE_UNSET ) return; // no value to push.
	if( val->value_type >= JSOX_VALUE_TYPED_ARRAY && val->value_type <= JSOX_VALUE_TYPED_ARRAY_MAX ) {
		
		//lprintf( "Setting value type as JSOX_VALUD_TYPED_ARRAY+%d",val->value_type - JSOX_VALUE_TYPED_ARRAY );
		if( (val->value_type - JSOX_VALUE_TYPED_ARRAY) >= 0 && (val->value_type - JSOX_VALUE_TYPED_ARRAY) < 12 ) {
			struct jsox_value_container *innerVal = (struct jsox_value_container *)GetDataItem( &val->contains, 0 );
			// A base64 payload is a string token.  A loose (unquoted) string cannot start
			// with a digit -- that lexes as a number -- so the stringifier quotes every
			// payload that does.  Decoding a number's decimal text invents bytes, and a
			// leading zero (a real base64 digit) is already lost by the time it gets here,
			// so refuse it rather than hand back something that cannot round-trip.
			if( innerVal && innerVal->value_type == JSOX_VALUE_NUMBER ) {
				if( !state->pvtError ) state->pvtError = VarTextCreate();
				vtprintf( state->pvtError, "Invalid base64 payload; a payload starting with a digit must be quoted at %" _size_f " %" _size_f ":%" _size_f, state->n, state->line, state->col );
				state->status = FALSE;
				return;
			}
			// `ab[]` carries no payload at all -- an empty buffer, not a decode.  Passing
			// the NULL through is safe now that DecodeBase64Ex guards a zero length.
			val->string = (char*)DecodeBase64Ex( innerVal ? innerVal->string : NULL
			                                   , innerVal ? innerVal->stringLen : 0
			                                   , &val->stringLen, NULL );
			{
				// The payload has to decode to a whole number of elements.  Anything that
				// emitted an f32 emitted a multiple of 4, so a remainder means the data is
				// damaged.  Truncating instead -- a 6-byte payload became a 1-element
				// Float32Array and the other 2 bytes were dropped without a word -- turns
				// malformed input into plausible-looking data, which is the worst of the
				// available outcomes.  ("ab" is index 0 and has no element size.)
				static const size_t elementSize[12] = { 1,1,1,1, 2,2, 4,4, 8,8, 4,8 };
				size_t per = elementSize[val->value_type - JSOX_VALUE_TYPED_ARRAY];
				if( per > 1 && ( val->stringLen % per ) ) {
					if( !state->pvtError ) state->pvtError = VarTextCreate();
					vtprintf( state->pvtError, "bad encoding for typed array data; %" _size_f " bytes is not a multiple of %" _size_f " at %" _size_f " %" _size_f ":%" _size_f
					        , val->stringLen, per, state->n, state->line, state->col );
					Release( val->string );
					val->string = NULL;
					val->stringLen = 0;
					state->status = FALSE;
					return;
				}
			}
		}
	}
	AddDataItem( pdl, val );
#ifdef DEBUG_CLASS_STATES
	lprintf( "RESET CLASS NAME %.*s", (int)val->classNameLen, val->className );
#endif
	val->className = NULL;
	val->classNameLen = 0;
	// the flag describes the key this value was filed under, so it goes no further
	// than the value it was copied out with
	val->bNameIsComplex = FALSE;
}

// An object or array in a key position is the key itself, not a value:
// `map{{id:1}:x}`, `map{[1,2]:x}`.  There is no lexing it as a name -- a name is
// one token -- so the opening bracket is treated as a quote whose mate is the
// matching close, with nesting counted and strings and comments stepped over,
// and the whole text is copied out and handed to the consumer to parse as a
// document of its own.
//
// The text is collected into val.string, the way an ordinary field name is, so
// the ':' handler moves it to val.name with the code already there, and so it is
// relocated along with everything else when an output buffer has to grow because
// the document arrived across more than one write().
static void startComplexName( struct jsox_parse_state *state, struct jsox_output_buffer* output, TEXTRUNE c ) {
	state->gatheringComplexName = TRUE;
	state->nameIsComplex = TRUE;
	state->complexNameDepth = 0;
	state->complexNameClose[state->complexNameDepth++] = ( c == '{' ) ? '}' : ']';
	state->complexNameQuote = 0;
	state->complexNameEscape = FALSE;
	state->complexNameComment = 0;
	// A tag collected just before the bracket is part of the key, so the text it is
	// already gathering continues here; a bare bracket starts the text itself.  A tag
	// that completed on its own -- a quoted one, or one a delimiter ended -- has
	// written its nul already, and the text runs on through it, so take it back off.
	if( !state->val.string )
		state->val.string = output->pos;
	else if( output->pos > state->val.string && output->pos[-1] == 0 )
		output->pos--;
	output->pos += ConvertToUTF8( output->pos, c );
	state->val.stringLen = output->pos - state->val.string;
	state->completedString = FALSE;
}

static void gatherComplexName( struct jsox_parse_state *state, struct jsox_output_buffer* output, TEXTRUNE c ) {
	// every character of the key is kept, comments and all, so that what the
	// consumer parses is what the document said
	output->pos += ConvertToUTF8( output->pos, c );
	state->val.stringLen = output->pos - state->val.string;

	if( state->complexNameComment ) {
		if( state->complexNameComment == 1 ) {
			if( c == '/' ) { state->complexNameComment = 2; return; }
			if( c == '*' ) { state->complexNameComment = 3; return; }
			// a solitary '/' opens nothing, and this character may still be a bracket
			// or a quote, so fall through to the tests below
			state->complexNameComment = 0;
		}
		else if( state->complexNameComment == 2 ) {
			if( c == 10 || c == 13 || c == 0x2028 || c == 0x2029 )
				state->complexNameComment = 0;
			return;
		}
		else if( state->complexNameComment == 3 ) {
			if( c == '*' ) state->complexNameComment = 4;
			return;
		}
		else {
			if( c == '/' ) state->complexNameComment = 0;
			else if( c != '*' ) state->complexNameComment = 3; // another '*' can still close
			return;
		}
	}
	if( state->complexNameQuote ) {
		if( state->complexNameEscape ) state->complexNameEscape = FALSE;
		else if( c == 92/*backslash*/ ) state->complexNameEscape = TRUE;
		else if( c == state->complexNameQuote ) state->complexNameQuote = 0;
		return;
	}
	if( c == '"' || c == 39/*single quote*/ || c == '`' ) { state->complexNameQuote = c; return; }
	if( c == '/' ) { state->complexNameComment = 1; return; }
	if( c == '{' || c == '[' ) {
		if( state->complexNameDepth >= JSOX_MAX_COMPLEX_NAME_DEPTH ) {
			state->gatheringComplexName = FALSE;
			state->nameIsComplex = FALSE;
			state->status = FALSE;
			if( !state->pvtError ) state->pvtError = VarTextCreate();
			vtprintf( state->pvtError, "an object or array key nests deeper than %d; fault while parsing at %" _size_f "  %" _size_f ":%" _size_f, JSOX_MAX_COMPLEX_NAME_DEPTH, state->n, state->line, state->col );
			return;
		}
		state->complexNameClose[state->complexNameDepth++] = ( c == '{' ) ? '}' : ']';
		return;
	}
	if( c == '}' || c == ']' ) {
		// a '}' closes only a '{'; counting depth alone let `{ [ my-key:3 } }` pass
		if( c != state->complexNameClose[state->complexNameDepth - 1] ) {
			state->gatheringComplexName = FALSE;
			state->nameIsComplex = FALSE;
			state->status = FALSE;
			if( !state->pvtError ) state->pvtError = VarTextCreate();
			vtprintf( state->pvtError, "mismatched bracket in an object or array key; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
			return;
		}
		if( !--state->complexNameDepth ) {
			state->gatheringComplexName = FALSE;
			state->word = JSOX_WORD_POS_AFTER_FIELD;
			state->completedString = TRUE;
		}
	}
}

// An object or array collected in a key position is only a key if a ':' follows.
// Reaching a ',' or a '}' instead means the brackets sat where a class definition's
// field name belongs -- `p{{a:1},b}` -- which is not a name at all.  Without this
// the collected text became the field name itself, silently.
static LOGICAL complexNameNeedsColon( struct jsox_parse_state *state, TEXTRUNE c ) {
	if( !state->nameIsComplex ) return FALSE;
	state->nameIsComplex = FALSE;
	state->status = FALSE;
	if( !state->pvtError ) state->pvtError = VarTextCreate();
	vtprintf( state->pvtError, "an object or array in a field name position must be followed by ':'; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
	return TRUE;
}

// TRUE when the bracket at hand opens a key rather than a value.
static LOGICAL atComplexNameStart( struct jsox_parse_state *state ) {
	return state->parse_context == JSOX_CONTEXT_OBJECT_FIELD
	    // Not in a positional class body.  JSOX_CONTEXT_OBJECT_FIELD covers all three
	    // -- a plain object, a definition like `p{a,b}` and a positional body like
	    // `p{{x:1},2}` -- and objectContext is what tells them apart.  In a positional
	    // body the brackets are the value itself, which this read as the key of the
	    // slot it was filling: `q{a,b}q{{x:1},2}` gave `{ a: '{x:1}2' }`.
	    //
	    // A tagged object is indistinguishable from a definition until its first ':'
	    // arrives, so `map{...}` is still CLASS_FIELD here and the key has to be
	    // collected on that reading.  If no ':' follows, the ',' and '}' handlers say
	    // so: it was a definition with a bracket where a field name belongs.
	    && state->objectContext != JSOX_OBJECT_CONTEXT_CLASS_VALUE
	    && ( state->val.string
	       // A tag gathered where a key belongs -- `map{ref[1]:x}`, `map{tag{a:1}:x}`.
	       // The container is part of the key, so the bracket continues the token
	       // already being collected and the key's text is the tag and the container
	       // together.  Without this the bracket opened a value instead:
	       // `map{tag{a:1}:x}` failed as a duplicate colon and `map{ref[1]:x}` built a
	       // key that silently dropped the entry.
	       // A key's own text ends at JSOX_WORD_POS_FIELD in a root object's body
	       // and at JSOX_WORD_POS_END in a tagged one's.
	       ? ( ( state->word == JSOX_WORD_POS_FIELD || state->word == JSOX_WORD_POS_END )
	         && state->val.value_type == JSOX_VALUE_STRING )
	       : ( state->val.value_type == JSOX_VALUE_UNSET
	         && ( state->word == JSOX_WORD_POS_RESET || state->word == JSOX_WORD_POS_FIELD ) ) );
}


int jsox_parse_add_data( struct jsox_parse_state *state
                            , const char * msg
                            , size_t msglen )
{
	/* I guess this is a good parser */
	TEXTRUNE c;
	PJSOX_PARSE_BUFFER input;
	struct jsox_output_buffer* output;
	int string_status;
	int retval = 0;
	if( !state->status )
		return -1;

	if( msg && msglen ) {
		if( ( input = (PJSOX_PARSE_BUFFER)PeekQueue( state->inBuffers[0] ) ) ) {
			size_t used = input->pos - input->buf;
			size_t unused = input->size - used;
			if( input->tempBuf || ( unused < 6 ) ) {
				const char *newBuf = NewArray( const char, unused + msglen );
				memcpy( (char*)newBuf, input->pos, unused );
				memcpy( (char*)newBuf + unused, msg, msglen );
				if( input->tempBuf )
					Deallocate( CPOINTER, input->buf );
				input->pos = input->buf = newBuf;
				input->size = unused+msglen;
				input->tempBuf = TRUE;
			}
		}
		// no input; or this buffer wasn't appended to the previous buffer...
		if( !input || !input->tempBuf )
		{
			input = GetFromSet( JSOX_PARSE_BUFFER, &state->parseBuffers );
			input->pos = input->buf = msg;
			input->size = msglen;
			input->tempBuf = FALSE;
			EnqueLinkNL( state->inBuffers, input );
		}
		if( state->gatheringString
			|| state->val.string // already assigned to an existing outbuffer
			|| state->gatheringNumber
			|| state->word == JSOX_WORD_POS_FIELD
			|| state->parse_context == JSOX_CONTEXT_OBJECT_FIELD ) {
			// have to extend the previous output buffer to include this one instead of allocating a split string.
			size_t offset;
			size_t offset2;
			output = (struct jsox_output_buffer*)DequeLinkNL( state->outQueue );
			//lprintf( "output from before is %p", output );
			if( output ) {
				offset = (output->pos - output->buf);
			}
			offset2 = ( state->val.string && output ) ? (state->val.string - output->buf) : 0;
			if( output ) {
				AddLink( state->outValBuffers, output->buf );
				output->buf = NewArray( char, output->size + msglen + 1 );
				if( state->val.string ) {
					MemCpy( output->buf + offset2, state->val.string, offset - offset2 );
					state->val.string = output->buf + offset2;
				}
			} else {
				output = (struct jsox_output_buffer*)GetFromSet( JSOX_PARSE_BUFFER, &state->parseBuffers );
				offset = state->val.stringLen;
				output->size = state->val.stringLen;
				output->buf = NewArray( char, output->size + msglen + 1 );
				MemCpy( output->buf, state->val.string, state->val.stringLen );
				
				state->val.string = output->buf;
			}
			output->size += msglen;
			//lprintf( "previous val:%s", state->val.string, state->val.string );
			output->pos = output->buf + offset;
			PrequeLink( state->outQueue, output );
		}
		else {
			output = (struct jsox_output_buffer*)GetFromSet( JSOX_PARSE_BUFFER, &state->parseBuffers );
			output->pos = output->buf = NewArray( char, msglen + 1 );
			output->size = msglen;
			EnqueLinkNL( state->outQueue, output );
		}
	}
	else {
		// zero length input buffer... terminate a number.
		if( state->gatheringNumber ) {
			//console.log( "Force completed.")
			output = (struct jsox_output_buffer*)DequeLinkNL( state->outQueue );
			output->pos[0] = 0;
			PushLink( state->outBuffers, output );
			state->gatheringNumber = FALSE;
			//lprintf( "result with number:%s", state->val.string );
			if( state->numberFromDate ) {
				state->val.stringLen = ( output->pos - state->val.string );
				state->val.value_type = JSOX_VALUE_DATE;
			} else if( state->numberFromBigInt ) {
				state->val.stringLen = ( output->pos - state->val.string );
				// The consumer is handed this text and builds the BigInt from it, there being
				// no integer here wide enough to hold the value, so the sign has to be in the
				// text.  It was not -- the sign lives in state->negative, which only the
				// converted-number path below ever applied -- so `-5n` parsed as `5n`, and
				// `negative` was not cleared here either, so the dropped sign could go on to
				// flip the next number in the document.  The sign cannot simply be collected
				// with the digits: the lexer reads a radix prefix and a date by position
				// within val.string ('0' at [0], 'x' at [1], the dashes at 4 and 7), and a
				// leading '-' would shift all of that.  So it goes in at the end, moving the
				// text and its nul up by one.  The '-' in the input produced no output byte
				// of its own, so that byte is available.
				if( state->negative ) {
					size_t copy = state->val.stringLen + 1;
					while( copy-- ) state->val.string[copy + 1] = state->val.string[copy];
					state->val.string[0] = '-';
					state->val.stringLen++;
					output->pos++;
					state->negative = FALSE;
				}
				state->val.value_type = JSOX_VALUE_BIGINT;
			} else {
				if( state->val.float_result ) {
					CTEXTSTR endpos;
					state->val.result_d = FloatCreateFromText( state->val.string, &endpos );
					if( state->negative ) { state->val.result_d = -state->val.result_d; state->negative = FALSE; }
				}
				else {
					state->val.result_n = IntCreateFromText( state->val.string );
					if( state->negative ) { state->val.result_n = -state->val.result_n; state->negative = FALSE; }
				}
				state->val.value_type = JSOX_VALUE_NUMBER;
			}
			if( state->parse_context == JSOX_CONTEXT_UNKNOWN ) {
				state->completed = TRUE;
			}
			else { // this is a flush; and there's still an open object, array, etc.
				if( !state->pvtError ) state->pvtError = VarTextCreate();
				vtprintf( state->pvtError, "Fault while parsing; unexpected end of stream at %" _size_f "  %" _size_f ":%" _size_f, state->n, state->line, state->col );
				state->status = FALSE;
				return -1;
			}
			retval = 1;
		}else {
			// end of buffer, and nothing at all to process.
			if( state->inBuffers[0]->Top == state->inBuffers[0]->Bottom ) {
				if( state->parse_context != JSOX_CONTEXT_UNKNOWN ) {
					if( !state->pvtError ) state->pvtError = VarTextCreate();
					vtprintf( state->pvtError, "Fault while parsing; unexpected end of stream at %" _size_f "  %" _size_f ":%" _size_f, state->n, state->line, state->col );
					state->status = FALSE;
					return -1;
				}
				// A bare word that is a prefix of a keyword -- 'fal', 'tru', 'nul',
				// 'Na', 'In', 'undefine' ... -- reaches the end of input still
				// mid-match, with no following character to trigger the usual
				// recovery, so it never becomes the string it plainly is.  Recover it
				// here exactly as a delimiter would have; JSOX's own parser gained
				// the same step in 1.2.123.
				if( state->val.value_type == JSOX_VALUE_UNSET
				 && state->word != JSOX_WORD_POS_RESET ) {
					// the buffer that carried the input was already retired when it was
					// consumed (nothing was pending in it), so take a fresh one for the
					// recovered text to live in; val.string will point into it.  The
					// longest partial keyword is 8 characters ("undefine", "-Infinit").
					output = (struct jsox_output_buffer*)GetFromSet( JSOX_PARSE_BUFFER, &state->parseBuffers );
					output->pos = output->buf = NewArray( char, 16 );
					output->size = 16;
					recoverIdent( state, output, 32/*' '*/ ); // space is not appended
					output->pos[0] = 0;
					PushLink( state->outBuffers, output );
				}
				if( state->val.value_type || state->word != JSOX_WORD_POS_RESET ) {
					state->completed = 1;
				}
			}
		}
	}

	while( state->status && ( input = (PJSOX_PARSE_BUFFER)DequeLinkNL( state->inBuffers ) ) ) {
		size_t newN;
		output = (struct jsox_output_buffer*)DequeLinkNL( state->outQueue );
		//lprintf( "output is %p", output );
		state->n = input->pos - input->buf;
		if( state->n > input->size ) DebugBreak();
	gatherStringInput:
		if( state->gatheringString ) {
			string_status = gatherStringX( state, input->buf, &input->pos, input->size, &output->pos, state->gatheringStringFirstChar );
			if( string_status < 0 ) {
				state->status = FALSE;
				state->gatheringString = FALSE;
			} else if( string_status > 0 )
			{
				state->gatheringString = FALSE;
				state->n = input->pos - input->buf;
				if( state->n > input->size ) DebugBreak();
				state->val.stringLen = (output->pos - state->val.string)-1;
#ifdef DEBUG_STRING_LENGTH
				lprintf( "Update stringLen  collcting string :%zu", state->val.stringLen );
#endif
#ifdef DEBUG_PARSING
				lprintf( "STRING1: %s %zu", state->val.string, state->val.stringLen );
#endif
				if( state->status ) {
					state->val.value_type = JSOX_VALUE_STRING;
					state->completedString = TRUE;
				}
			}
			else {
				state->n = input->pos - input->buf;
				if( state->n > input->size ) {
					DebugBreak();
				}
			}
		}
		if( state->gatheringNumber ) {
			//lprintf( "continue gathering a string" );
			goto continueNumber;
		}

		//lprintf( "Completed at start?%d", state->completed );
		while( state->status && (state->n < input->size) && ( (c = GetUtfChar( &input->pos ))!= JSOX_BADUTF8) )
		{
#if defined( DEBUG_PARSING ) && defined( DEBUG_CHARACTER_PARSING )
			lprintf( "parse character %c %d %d %d %d", c<32?'.':c, state->word, state->parse_context, state->val.value_type, state->word );
#endif
			// A sign only reaches the next character; whatever that is either starts
			// the number it belongs to or ends its claim on one.  Captured and cleared
			// here so exactly one character sees it.
			//
			// Declared and assigned separately, deliberately: `goto continueNumber`
			// above jumps from outside this loop into the middle of its body, and C++
			// forbids a jump that bypasses an *initialization* -- gcc rejects the whole
			// translation unit ("crosses initialization of sawSignPending"), MSVC only
			// warns.  A bare declaration is nothing to bypass.  (It cannot be const for
			// the same reason: a const needs its initializer.)  The goto path skips the
			// one read below along with the assignment, and every ordinary iteration
			// assigns before reading.
			LOGICAL sawSignPending;
			sawSignPending = state->signPending;
			state->signPending = FALSE;

			state->col++;
			newN = input->pos - input->buf;
			if( newN > input->size ) {
				// partial utf8 character across buffer boundaries.
				//DebugBreak();
				break;
			}
			state->n = newN;
			if( state->gatheringComplexName ) {
				jsox_countLine( state, c, input->pos, input->buf + input->size );
				gatherComplexName( state, output, c );
				continue;
			}
			// A sign binds to the literal it precedes, so the very next character has to
			// begin one: a digit, a '.', or the 'I'/'N' of Infinity/NaN.  Anything else
			// leaves the sign with no number -- "+ 8" is a second value ("1 + 3" is an
			// expression, not JSOX), and "+_0" quietly dropped the sign and produced the
			// string "_0" ('_' is a digit separator, but it cannot start the number).
			if( sawSignPending
			 && !( ( c >= '0' && c <= '9' ) || c == '.' || c == 'I' || c == 'N' ) ) {
				state->status = FALSE;
				if( !state->pvtError ) state->pvtError = VarTextCreate();
				vtprintf( state->pvtError, "extra data after token; sign is not followed by a number at %" _size_f "  %" _size_f ":%" _size_f, state->n, state->line, state->col );
				break;
			}
			if( state->comment ) {
				jsox_countLine( state, c, input->pos, input->buf + input->size );
				if( state->comment == 1 ) {
					if( c == '*' ) { state->comment = 3; continue; }
					if( c == '/' ) { state->comment = 2; continue; }
					// Only '//' and '/*' open a comment.  A solitary '/' is an ordinary
					// token character, so `www.example.com/file.name` is one unquoted
					// string rather than a fault.  recoverIdent() carries the same
					// token-state handling every other text character gets, so the
					// solidus is appended through it, and the character that followed
					// it falls through to the dispatch below.  That character is
					// neither '/' nor '*', so this branch cannot be re-entered --
					// re-dispatching the solidus itself would spin here.
					state->comment = 0;
					recoverIdent( state, output, '/' );
				}
				if( state->comment == 2 ) {
					// a '//' or '#' comment ends at any of the four ECMAScript line
					// terminators; this state skips the characters that the shared
					// whitespace test would otherwise see, so it checks them here.
					if( c == '\n' || c == '\r'
					 || c == 0x2028 || c == 0x2029 ) { state->comment = 0; continue; }
					else continue;
				}
				if( state->comment == 3 ) {
					if( c == '*' ) { state->comment = 4; continue; }
					else continue;
				}
				if( state->comment == 4 ) {
					if( c == '/' ) { state->comment = 0; continue; }
					else { if( c != '*' ) state->comment = 3; continue; }
				}
			}
			if( c > 127 ) {
				// irrelativent.
				if( c == 0x2028 || c == 0x2029 || c == 0xfeff ) {
					goto whitespace;
				}
				if( !state->val.string )  state->val.string = output->pos;
				state->val.value_type = JSOX_VALUE_STRING;
				output->pos += ConvertToUTF8( output->pos, c );
#ifdef DEBUG_PARSING
				lprintf( "Collected .. %d %c  %*.*s", c, c, (int)( output->pos - state->val.string ), (int)( output->pos - state->val.string ), state->val.string );
#endif
				state->val.stringLen = output->pos - state->val.string;
#ifdef DEBUG_STRING_LENGTH
				lprintf( "Update stringLen  unicode character:%zu", state->val.stringLen );
#endif
			}
			else switch( c )
			{
			case '#':
				if( !state->comment ) state->comment = 2; // pretend this is the second slash.
				break;
			case '/':
				if( !state->comment ) state->comment = 1;
				break;
			case '{':
				if( atComplexNameStart( state ) ) {
					startComplexName( state, output, c );
					break;
				}
				// `Tag{...}` is legal; `8{...}` and `true{...}` are not -- neither a number
				// nor a keyword can name a class
				if( !valueCanTagOrBeTagged( state->val.value_type ) )
					if( twoValuesNoSeparator( state ) ) break;
				openObject( state, output, c );
				break;

			case '[':
				if( atComplexNameStart( state ) ) {
					startComplexName( state, output, c );
					break;
				}
				if( !valueCanTagOrBeTagged( state->val.value_type ) )
					if( twoValuesNoSeparator( state ) ) break;
				recoverIdent(state,output,c);  // gather any preceeding string.
				//openArray( state, output, c );
				break;

			case ':':
				recoverIdent(state,output,c);
				if( state->parse_context == JSOX_CONTEXT_OBJECT_FIELD )
				{
					// 0 length strings are OK.
					if( state->objectContext == JSOX_OBJECT_CONTEXT_CLASS_FIELD ) {
						// A class body is all-named or all-positional; mixing has no reading, since the
						// loose values would have to go somewhere -- first? last? into whatever slots are
						// unclaimed?  `au{name,age:2}` collected `name` as a field name and then met a
						// value, so it fails rather than silently dropping the fields collected so far.
						if( GetLinkCount( state->current_class->fields ) != 0 ) {
							state->status = FALSE;
							if( !state->pvtError ) state->pvtError = VarTextCreate();
							vtprintf( state->pvtError, "class body mixes named and positional values; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
							break;
						}
						if( GetLinkCount( state->current_class->fields ) == 0 ) {
							jsox_class_index_drop( state, state->current_class );
							DeleteLink( &state->classes, state->current_class );
							DeleteFromSet( JSOX_CLASS, &state->classPool, state->current_class );
							state->current_class = NULL;
							state->objectContext = JSOX_OBJECT_CONTEXT_CLASS_NORMAL;
						}
						// need to establish whether this is a tag definition state
						// or tagged-revival revival, or just a prototyped object that's not a tag-revival.
						//lprintf( "This would be a default value for the object... if I ignore this..." );
					}
					else if( state->objectContext == JSOX_OBJECT_CONTEXT_CLASS_VALUE
					     && state->current_class_item > 0 ) {
						// the same rule from the other side: a field naming itself after a positional
						// value has already claimed a slot
						state->status = FALSE;
						if( !state->pvtError ) state->pvtError = VarTextCreate();
						vtprintf( state->pvtError, "class body mixes named and positional values; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
						break;
					}
					state->word = JSOX_WORD_POS_RESET;
					state->val.name = state->val.string;
					state->val.nameLen = state->val.stringLen;
					// tell the consumer whether that name is a field name or the text of an
					// object or array used as the key; the characters alone cannot say
					state->val.bNameIsComplex = state->nameIsComplex;
					state->nameIsComplex = FALSE;
					state->val.string = NULL;
					state->val.stringLen = 0;
					// classname will later indicate this was a class...
					// this can no longer be a prototype definition (class_field)
					// but if it's a value, we want to stay that we're collecting class values.
					state->parse_context = JSOX_CONTEXT_OBJECT_FIELD_VALUE;
					state->val.value_type = JSOX_VALUE_UNSET;
				}
				else
				{
					if( !state->pvtError ) state->pvtError = VarTextCreate();
					if( state->parse_context == JSOX_CONTEXT_IN_ARRAY )
						vtprintf( state->pvtError, "(in array, got colon out of string):parsing fault; unexpected %s at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
					else
						vtprintf( state->pvtError, "(outside any object, got colon out of string):parsing fault; unexpected %s at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
					state->status = FALSE;
				}
				break;
			case '}':
				if( complexNameNeedsColon( state, c ) ) break;
				{
					int emitObject;
					emitObject = TRUE;
					if( state->word == JSOX_WORD_POS_AFTER_FIELD ) {
						state->word = JSOX_WORD_POS_RESET;
					}
					if( state->word == JSOX_WORD_POS_END ) {
						// allow starting a new word
						state->word = JSOX_WORD_POS_RESET;
					}

					if( state->parse_context == JSOX_CONTEXT_OBJECT_FIELD ) {

						if( state->current_class ) {
							if( state->objectContext == JSOX_OBJECT_CONTEXT_CLASS_FIELD ) {
								// allow blank comma at end to not be a field
								if( state->val.string ) {
									struct jsox_class_field* field = GetFromSet( JSOX_CLASS_FIELD, &state->class_fields );

									field->name = state->val.string;
									field->nameLen = output->pos - state->val.string;
									( *output->pos++ ) = 0;
									state->val.string = NULL;
#ifdef DEBUG_CLASS_STATES
									lprintf( "ClosingObject Adding field to class %p %s %p", state->current_class, state->current_class->name, state->current_class->fields );
#endif
									AddLink( &state->current_class->fields, field );
									//AddLink( &state->current_class->fields, state->val.string );
								}
								JSOX_RESET_STATE_VAL();
								if( GetLinkCount( state->current_class->fields ) == 0 ) {
									// `Tag{}` -- nothing at all between the brackets.  A definition with no
									// fields names nothing and could never be instantiated, so an empty body
									// is not one; it is a tagged object with no fields.  `map{}` is exactly
									// how an empty Map is written, and it used to produce no value at all --
									// "Pending value could not complete" in the node addon -- while
									// `foo{a:1} foo{}` swallowed the second value silently.  Drop the class
									// this open created on speculation and let the object out carrying its
									// className for the consumer to revive, which is the same resolution the
									// ':' handler makes when a gathered field name turns out to be a key.
									jsox_class_index_drop( state, state->current_class );
									DeleteLink( &state->classes, state->current_class );
									DeleteFromSet( JSOX_CLASS, &state->classPool, state->current_class );
									state->current_class = NULL;
									state->objectContext = JSOX_OBJECT_CONTEXT_CLASS_NORMAL;
								}
								else
									emitObject = FALSE;
								state->word = JSOX_WORD_POS_RESET;
								//break;
							}
							else if( state->objectContext == JSOX_OBJECT_CONTEXT_CLASS_VALUE ) {
								if( state->val.value_type != JSOX_VALUE_UNSET ) {
									if( state->current_class->fields ) {
										if( !state->val.name ) {
											// a loose value claiming a slot after a field named itself -- see the colon
											// handler; more values pushed than slots claimed means a name came first
											if( state->elements[0]->Cnt > state->current_class_item ) {
												state->status = FALSE;
												if( !state->pvtError ) state->pvtError = VarTextCreate();
												vtprintf( state->pvtError, "class body mixes named and positional values; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
												break;
											}
											struct jsox_class_field* field = ( struct jsox_class_field* )GetLink( &state->current_class->fields, state->current_class_item++ );
											// A positional instance is matched to its definition by index, so a
											// body carrying more values than the class has fields walks off the
											// end of the list -- GetLink returns NULL, and this used to
											// dereference it.  `author{name} author{1,2}` in a stream was a
											// hard crash; the nested form already reported the error, because
											// it reaches the no-fields branch below instead.
											if( !field ) {
												if( !state->pvtError ) state->pvtError = VarTextCreate();
												vtprintf( state->pvtError, "class field has no matching field definitions; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f
													, jsox_runeText( state, c ), state->n, state->line, state->col );
												state->status = FALSE;
												break;
											}
											state->val.name = field->name;
											state->val.nameLen = field->nameLen;
										}
									}
									else {
										if( !state->val.name ) {
											vtprintf( state->pvtError, "State error; class fields, class has no fields, and one was needed; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f
												, jsox_runeText( state, c ), state->n, state->line, state->col );
											state->status = FALSE;
											break;
										}
									}
								} // otherwise it's just a close after an empty comma...
							}
						}
						if( emitObject )  // there isn't a value for this...
							pushValue( state, state->elements, &state->val );

						//if( _DEBUG_PARSING ) lprintf( "close object; empty object", val, elements );
					}
					else if( state->parse_context == JSOX_CONTEXT_OBJECT_FIELD_VALUE ) {
						// current class doesn't really matter... we only get here after a ':'
						// which will have faulted or not...
						// this is just push the value.
						if( state->val.value_type != JSOX_VALUE_UNSET )
							pushValue( state, state->elements, &state->val );
						else {
							if( state->word != JSOX_WORD_POS_RESET ) {
								recoverIdent( state, output, c );
								pushValue( state, state->elements, &state->val );
							} else {
								if( !state->pvtError ) state->pvtError = VarTextCreate();
								vtprintf( state->pvtError, "Fault while parsing no value on field object before closing '}'; unexpected %s at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
								state->status = FALSE;
							}
						}
					}
					else {
						if( state->val.value_type != JSOX_VALUE_UNSET ) {
							//pushValue( state, state->elements, &state->val );
						} else {
							if( !state->pvtError ) state->pvtError = VarTextCreate();
							vtprintf( state->pvtError, "Fault while parsing(3); unexpected %s at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
							state->status = FALSE;
							break;
						}
					}

					{
						struct jsox_parse_context* old_context = ( struct jsox_parse_context* )PopLink( state->context_stack );
						//if( _DEBUG_PARSING_STACK ) console.log( "object pop stack (close obj)", context_stack.length, old_context );

						state->val.contains = state->elements[0];
						state->val._contains = state->elements;
						if( old_context ) {
							state->parse_context = old_context->context; // this will restore as IN_ARRAY or OBJECT_FIELD

							// lose current class in the pop; have; have to report completed status before popping.
							//
							// `!current_class` was standing in for "this is not a class definition",
							// but current_class is equally set while *instantiating* a defined class,
							// so a class-tagged record at the root never completed as its own
							// message: `author{a} author{1} author{2}` in one buffer delivered only
							// {a:2}, and `author{a} author{1} 8` delivered only the 8.  emitObject is
							// already exactly the question being asked -- it is cleared only in the
							// class-definition branch above, which is the one close that produces no
							// value.
							if( state->parse_context == JSOX_CONTEXT_UNKNOWN ) {
								if( emitObject )
									state->completed = TRUE;
							}

							state->elements = old_context->elements;
							state->val.name = old_context->name;
							state->val.nameLen = old_context->nameLen;
							state->val.bNameIsComplex = old_context->bNameIsComplex;
							state->val.className = old_context->className;
							state->val.classNameLen = old_context->classNameLen;
							state->current_class = old_context->current_class;
							state->current_class_item = old_context->current_class_item;
							state->arrayType = old_context->arrayType;
#ifdef DEBUG_ARRAY_TYPE
							lprintf( "close object restore arrayType:%d",state->arrayType );
#endif
							state->objectContext = old_context->objectContext;
#ifdef DEBUG_CLASS_STATES
							lprintf( "POP CLASS NAME %s %s %p", state->val.className, state->current_class ? state->current_class->name : "", state->current_class ? state->current_class->fields : 0 );
#endif
							DeleteFromSet( JSOX_PARSE_CONTEXT, state->parseContexts, old_context );

							if( emitObject )
								state->val.value_type = JSOX_VALUE_OBJECT;
							else
								state->val.value_type = JSOX_VALUE_UNSET;
							state->val.string = NULL;
						} else {
							vtprintf( state->pvtError, "Close } without open: %s at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
							state->status = FALSE;
						}
					}
				}
				break;
			case ']':
				if( state->parse_context == JSOX_CONTEXT_IN_ARRAY )
				{
#ifdef DEBUG_PARSING
					lprintf( "close array, push last element: %d", state->val.value_type );
#endif
					if( state->val.value_type != JSOX_VALUE_UNSET ) {
						if( state->val.string ) {
							// A value that completed on its own -- a number, a BigInt, a date --
							// has already written its nul and set stringLen.  Measuring again
							// here counted that nul as part of the text, so the text came out one
							// byte too long.  Nothing noticed for a number, which is consumed as
							// result_n/result_d, but a BigInt is handed to the consumer as text:
							// the node addon compiled "5n " as script source, got an empty
							// MaybeLocal back, and `[5n]` aborted the process in
							// ToLocalChecked().  `[5n,6]` was fine, since only the value that
							// closes the array comes through here.  Only a value still being
							// gathered when ']' arrived needs its length taken here.
							if( state->val.value_type != JSOX_VALUE_STRING
							  && !( output->pos > state->val.string && output->pos[-1] == 0 ) ) {
								state->val.stringLen = output->pos - state->val.string;
#ifdef DEBUG_STRING_LENGTH
								lprintf( "Update stringLen  close array :%zu", state->val.stringLen );
#endif
#ifdef DEBUG_PARSING
								lprintf( "STRING3: %s %zu", state->val.string, state->val.stringLen );
#endif
								(*output->pos++) = 0;
							}
						}
						pushValue( state, state->elements, &state->val );
						JSOX_RESET_STATE_VAL();
						state->word = JSOX_WORD_POS_RESET;
					} else {
						if( state->word != JSOX_WORD_POS_RESET ) {
							recoverIdent( state, output, c );
							pushValue( state, state->elements, &state->val );
							JSOX_RESET_STATE_VAL();
							state->word = JSOX_WORD_POS_RESET;
						} else {
							// probaby a `,]` sort of thing, empty value, trailing comma, no extra element pushed
							// but not a syntax error
						}
					}

					if( state->arrayType >= 0 ) {
						state->val.value_type = (enum jsox_value_types)(JSOX_VALUE_TYPED_ARRAY + state->arrayType);
					}
					else
						state->val.value_type = JSOX_VALUE_ARRAY;

					//state->val.string = NULL;
					state->val.contains = state->elements[0];
					state->val._contains = state->elements;
					if( state->current_class )
						state->val.className = state->current_class->name;

					{
						struct jsox_parse_context *old_context = (struct jsox_parse_context *)PopLink( state->context_stack );
						//struct jsox_value_container *oldVal = (struct jsox_value_container *)GetDataItem( &old_context->elements, old_context->elements->Cnt - 1 );
						//oldVal->contains = state->elements;  // save updated elements list in the old value in the last pushed list.

						state->parse_context = old_context->context;
						state->elements = old_context->elements;
						state->val.name = old_context->name;
						state->val.nameLen = old_context->nameLen;
						state->val.bNameIsComplex = old_context->bNameIsComplex;
						state->val.className = old_context->className;
						state->val.classNameLen = old_context->classNameLen;
						state->current_class = old_context->current_class;
						state->current_class_item = old_context->current_class_item;
						state->objectContext = old_context->objectContext;
#ifdef DEBUG_CLASS_STATES
						lprintf( "POP2 CLASS NAME %s %s %p", state->val.className, state->current_class ? state->current_class->name : "", state->current_class ? state->current_class->fields : 0 );
#endif
						state->arrayType = old_context->arrayType;
#ifdef DEBUG_ARRAY_TYPE
						lprintf( "close array restore arrayType:%d",state->arrayType );
#endif
						DeleteFromSet( JSOX_PARSE_CONTEXT, state->parseContexts, old_context );
					}
					if( state->parse_context == JSOX_CONTEXT_UNKNOWN ) {
						state->completed = TRUE;
					}
				}
				else
				{
					if( !state->pvtError ) state->pvtError = VarTextCreate();
					vtprintf( state->pvtError, "bad context %d; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, state->parse_context, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
					state->status = FALSE;
				}
				break;
			case ',':
				if( complexNameNeedsColon( state, c ) ) break;
				if( state->parse_context == JSOX_CONTEXT_OBJECT_FIELD ) {
					if( state->objectContext == JSOX_OBJECT_CONTEXT_CLASS_VALUE ) {
						if( state->val.value_type != JSOX_VALUE_UNSET ) {
							// revive class value, get name from class definition
							if( state->current_class && state->current_class->fields ) {
								// a loose value claiming a slot after a field named itself -- see the colon
								// handler; more values pushed than slots claimed means a name came first
								if( state->elements[0]->Cnt > state->current_class_item ) {
									state->status = FALSE;
									if( !state->pvtError ) state->pvtError = VarTextCreate();
									vtprintf( state->pvtError, "class body mixes named and positional values; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
									break;
								}
								struct jsox_class_field *field = (struct jsox_class_field *)GetLink( &state->current_class->fields, state->current_class_item++ );
								// same overflow as the object-close path above: one value past the
								// end of the definition and GetLink hands back NULL
								if( !field ) {
									if( !state->pvtError ) state->pvtError = VarTextCreate();
									vtprintf( state->pvtError, "class field has no matching field definitions; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f
										, jsox_runeText( state, c ), state->n, state->line, state->col );
									state->status = FALSE;
									break;
								}
								state->val.name = field->name;
								state->val.nameLen = field->nameLen;
							}
							else if( !state->val.name ) {
								if( !state->pvtError ) state->pvtError = VarTextCreate();
								// `state->parse_context` was being passed as an extra argument ahead of
								// the format's own: '%c' printed the context as a character and every
								// position after it shifted by one, so the reported offset was the
								// character code and the column was dropped.
								vtprintf( state->pvtError, "class field has no matching field definitions; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
								state->status = FALSE;
								break;
							}
							pushValue( state, state->elements, &state->val );

							JSOX_RESET_STATE_VAL();
							//state->parse_context = JSOX_CONTEXT_CLASS_FIELD;
							state->word = JSOX_WORD_POS_RESET;
						}
					}

					else if( state->objectContext == JSOX_OBJECT_CONTEXT_CLASS_FIELD ) {
						if( state->current_class ) {
							struct jsox_class_field *field = GetFromSet( JSOX_CLASS_FIELD, &state->class_fields );
							field->name = state->val.string;
							field->nameLen = output->pos - state->val.string;
							(*output->pos++) = 0;
							state->val.string = NULL;
							state->val.value_type = JSOX_VALUE_UNSET;
#ifdef DEBUG_CLASS_STATES
							lprintf( "Comma Adding field to class %p %s %p", state->current_class, state->current_class->name, state->current_class->fields );
#endif
							AddLink( &state->current_class->fields, field );
							state->word = JSOX_WORD_POS_RESET;
						}
						else {
							if( !state->pvtError ) state->pvtError = VarTextCreate();
							vtprintf( state->pvtError, "lost class definition; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, state->parse_context, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
							state->status = FALSE;
						}
					}
					else {
						if( state->val.value_type != JSOX_VALUE_UNSET ) {
							if( !state->pvtError ) state->pvtError = VarTextCreate();
// fault
							vtprintf( state->pvtError, "invalid value where a field name is expected %" _size_f "  %" _size_f ":%" _size_f, state->parse_context, c, state->n, state->line, state->col );
							state->status = FALSE;
						}
					}
					// empty comma , field,field... woudlbe ,,,, '
				}
				else if( state->parse_context == JSOX_CONTEXT_IN_ARRAY ) {
					// A partial keyword ended by this comma -- [fal,1] -- is a string,
					// the same as it is in a field value below.  It has to be recovered
					// before the EMPTY default claims the slot, or the word is dropped
					// and the element silently becomes an elided one instead.
					if( state->word > JSOX_WORD_POS_END
					 && state->word < JSOX_WORD_POS_FIELD )
						recoverIdent( state, output, c );
					if( state->val.value_type == JSOX_VALUE_UNSET )
						state->val.value_type = JSOX_VALUE_EMPTY; // in an array, elements after a comma should init as undefined...
																 // undefined allows [,,,] to be 4 values and [1,2,3,] to be 4 values with an undefined at end.
					if( state->val.value_type != JSOX_VALUE_UNSET ) {
#ifdef DEBUG_PARSING
						lprintf( "back in array; push item %d", state->val.value_type );
#endif
						pushValue( state, state->elements, &state->val );
						JSOX_RESET_STATE_VAL();
						state->word = JSOX_WORD_POS_RESET;
					}
				}
				else if( state->parse_context == JSOX_CONTEXT_OBJECT_FIELD_VALUE ) {
					// after an array value, it will have returned to OBJECT_FIELD anyway
					if( state->word > JSOX_WORD_POS_END
						&& state->word < JSOX_WORD_POS_AFTER_FIELD )
						recoverIdent( state, output, c );
#ifdef DEBUG_PARSING
					lprintf( "comma after field value, push field to object: %s", state->val.name );
#endif
					state->parse_context = JSOX_CONTEXT_OBJECT_FIELD;
					state->word = JSOX_WORD_POS_RESET;
					if( state->val.value_type != JSOX_VALUE_UNSET )
						pushValue( state, state->elements, &state->val );
					else {
						if( !state->pvtError ) state->pvtError = VarTextCreate();
						vtprintf( state->pvtError, "missing value for object field; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
						state->status = FALSE;
						break;
					}
					JSOX_RESET_STATE_VAL();
				}
				else {
					state->status = FALSE;
					if( !state->pvtError ) state->pvtError = VarTextCreate();
					vtprintf( state->pvtError, "bad context; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
				}
				break;

			default:
				// A quoted string sets completedString, so it used to skip this block entirely and
				// fall through to the generic collector, which appended onto the finished buffer --
				// `["a" b]` came out as "a\0b", the tag's NUL terminator inside the value. Once
				// whitespace has ended it, a following token is a payload here just the same.
				if( state->val.value_type == JSOX_VALUE_STRING
				   && ( !state->completedString
				   || state->word == JSOX_WORD_POS_AFTER_FIELD
				   || state->word == JSOX_WORD_POS_RESET ) ) {
					// already faulted to a string?
					if( c == '\'' || c == '\"' || c == '`' ) {
						// at most two strings adjacent -- see the promote below
						if( state->val.className ) {
							state->status = FALSE;
							if( !state->pvtError ) state->pvtError = VarTextCreate();
							vtprintf( state->pvtError, "too many strings in a row; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
							break;
						}
#ifdef DEBUG_CLASS_STATES
						lprintf( "Setting classname for string here... %zu %.*s", state->val.stringLen, (int)state->val.stringLen, state->val.string );
#endif
						state->val.className = state->val.string;
						state->val.classNameLen = state->val.stringLen;
						state->val.string = output->pos;
						state->val.stringLen = 0;
						state->gatheringString = TRUE;
						state->gatheringStringFirstChar = c;
						goto gatherStringInput;
					}
					if( c == 32/*' '*/ || c == 13 || c == 10 || c == 9 || c == 11/*VT*/ || c == 12/*FF*/ || c == 0xFEFF || c == 0x2028 || c == 0x2029 ) {
						state->word = JSOX_WORD_POS_AFTER_FIELD;
						break;
					}
					if( state->word == JSOX_WORD_POS_AFTER_FIELD
					   || ( state->completedString && state->word == JSOX_WORD_POS_RESET ) ) {
						if( state->parse_context == JSOX_CONTEXT_OBJECT_FIELD
						   && state->objectContext != JSOX_OBJECT_CONTEXT_CLASS_VALUE ) {
							// gathering a field name, where two tokens are simply a fault
							state->status = FALSE;
							if( !state->pvtError ) state->pvtError = VarTextCreate();
							vtprintf( state->pvtError, "unquoted spaces between stings; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
							break;
						}
						// A new token starts here, and the string already held becomes its class tag.
						// At most two may be adjacent -- the tag and its payload -- so a third is a
						// run-on, reported the same way as the quoted form below.
						if( state->val.className ) {
							state->status = FALSE;
							if( !state->pvtError ) state->pvtError = VarTextCreate();
							vtprintf( state->pvtError, "too many strings in a row; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
							break;
						}
						// `tag payload`, both unquoted.  This used to be refused outright unless a class
						// was already being parsed ("? This is like doublestring revival"), even though
						// the same form with either half quoted was accepted -- and the promote path that
						// did exist dropped the character that triggered it, so the payload lost its first
						// letter.  An unregistered tag degrades to its payload, so `[a b]` is ["b"].
						( *output->pos++ ) = 0;   // terminate the tag before the payload starts
						state->val.className = state->val.string;
						state->val.classNameLen = state->val.stringLen;
						state->val.string = output->pos;
						state->val.stringLen = 0;
						state->word = JSOX_WORD_POS_END;
						state->completedString = FALSE;
						// falls through to collect this character as the payload's first
					}
					if( c < 128 ) ( *output->pos++ ) = c;
					else output->pos += ConvertToUTF8( output->pos, c );
					state->val.stringLen = output->pos - state->val.string;
#ifdef DEBUG_STRING_LENGTH
					lprintf( "Update stringLen  already an ident %s :%zu", jsox_runeText( state, c ), state->val.stringLen );
#endif
					break;
				}

				if( ( state->parse_context == JSOX_CONTEXT_OBJECT_FIELD  && state->objectContext != JSOX_OBJECT_CONTEXT_CLASS_VALUE )
				) {
#ifdef DEBUG_PARSING
					if( state->val.string )
						lprintf( "gathering object field:%s  %td %.*s", jsox_runeText( state, c ), ( output->pos - state->val.string ), (int)( output->pos - state->val.string ), state->val.string );
					else
						lprintf( "Gathering, but no string yet? %s", jsox_runeText( state, c ) );
#endif
					switch( c )
					{
					case '`':
						// this should be a special case that passes continuation to gatherString
						// but gatherString now just gathers all strings
					case '"':
					case '\'':
						if( state->val.value_type == JSOX_VALUE_STRING && state->val.className ) {
							state->status = FALSE;
							if( !state->pvtError ) state->pvtError = VarTextCreate();
							vtprintf( state->pvtError, "too many strings in a row; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
							break;
						}
						// At most two strings may be adjacent -- a class tag and its payload. With a tag
						// already held this used to skip the promotion below and simply replace the
						// payload, so a third string silently won: `["a" "b" "c"]` was ["c"].
						if( state->val.value_type == JSOX_VALUE_STRING && state->val.className ) {
							state->status = FALSE;
							if( !state->pvtError ) state->pvtError = VarTextCreate();
							vtprintf( state->pvtError, "too many strings in a row; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
							break;
						}
						if( state->word == JSOX_WORD_POS_FIELD
							|| ( state->val.value_type == JSOX_VALUE_STRING
								&& !state->val.className ) ) {
							(*output->pos++) = 0;
#ifdef DEBUG_PARSING
							lprintf( "Promoting previous string to... what? %zu %.*s", state->val.stringLen, (int)state->val.stringLen, state->val.string );
#endif
							state->val.className = state->val.string;
							state->val.classNameLen = state->val.stringLen;
#ifdef DEBUG_CLASS_STATES
							lprintf( "Setting classname HERE (why?): %.*s", (int)state->val.stringLen, state->val.string );
#endif
						}
#ifdef DEBUG_PARSING
						else {
							lprintf( "Was there already a string in progress?");
						}
#endif
						state->val.string = output->pos;
						state->gatheringString = TRUE;
						state->gatheringStringFirstChar = c;
						string_status = gatherStringX( state, input->buf, &input->pos, input->size, &output->pos, c );
						//lprintf( "string gather status:%d", string_status );
						if( string_status < 0 )
							state->status = FALSE;
						else if( string_status > 0 ) {
							state->gatheringString = FALSE;
							state->val.stringLen = (output->pos - state->val.string) - 1;
#ifdef DEBUG_STRING_LENGTH
							lprintf( "Update stringLen  collcting string :%zu", state->val.stringLen );
#endif
							if( state->parse_context == JSOX_CONTEXT_UNKNOWN ) state->completed = TRUE;
#ifdef DEBUG_PARSING
							lprintf( "STRING4: %s %zu", state->val.string, state->val.stringLen );
#endif
						}
						state->n = input->pos - input->buf;
						if( state->n > input->size ) DebugBreak();
						if( state->status ) {
							state->val.value_type = JSOX_VALUE_STRING;
							state->completedString = TRUE;
							state->word = JSOX_WORD_POS_AFTER_FIELD;
							//state->val.stringLen = (output->pos - state->val.string - 1);
							//lprintf( "Set string length:%d", state->val.stringLen );
						}
						break;
					case '\n':
					case ' ':
					//case 160 :// case '\xa0': // nbsp
					case '\t':
					case '\r':
					case '\v':
					case '\f':
					case 0x2028: // LS (Line separator)
					case 0x2029: // PS (paragraph separate)
					case 0xFEFF: // ZWNBS is WS though
					whitespace:
						jsox_countLine( state, c, input->pos, input->buf + input->size );
						if( state->word == JSOX_WORD_POS_END ) {
							state->word = JSOX_WORD_POS_RESET;
							if( state->parse_context == JSOX_CONTEXT_UNKNOWN ) {
								state->completed = TRUE;
							}
							break;
						}
						if( state->word == JSOX_WORD_POS_AFTER_FIELD ) {
							if( state->parse_context == JSOX_CONTEXT_UNKNOWN )
								state->completed = TRUE;
							break;
						} else if( state->word == JSOX_WORD_POS_RESET ) {
							break;
						} else if( state->word == JSOX_WORD_POS_FIELD ) {
							if( state->parse_context == JSOX_CONTEXT_UNKNOWN ) {
								state->completed = TRUE;
								break;
							}
							if( state->val.string ) {
								state->val.value_type = JSOX_VALUE_STRING;
								state->word = JSOX_WORD_POS_AFTER_FIELD;
							}
						}
						else {
							//state->status = FALSE;
							//if( !state->pvtError ) state->pvtError = VarTextCreate();
							//vtprintf( state->pvtError, "fault while parsing; whitespace unexpected at %" _size_f "  %" _size_f ":%" _size_f, state->n, state->line, state->col );	// fault
						}
						break;
					default:
						if( state->word == JSOX_WORD_POS_RESET && ( (c >= '0' && c <= '9') || (c == '+') || (c == '.') ) ) {
							goto beginNumber;
						}
						if( state->word == JSOX_WORD_POS_AFTER_FIELD && state->val.value_type != JSOX_VALUE_UNSET) {
							state->status = FALSE;
							if( !state->pvtError ) state->pvtError = VarTextCreate();
							//lprintf( "Val is:%s", state->val.string );
							vtprintf( state->pvtError, "fault while parsing; second string in field name at %" _size_f "  %" _size_f ":%" _size_f, state->n, state->line, state->col );	// fault
							break;
						} else if( state->word == JSOX_WORD_POS_RESET ) {
							state->word = JSOX_WORD_POS_FIELD;
							state->val.string = output->pos;
							state->val.value_type = JSOX_VALUE_STRING;
							state->completedString = FALSE;
						}
						state->val.value_type = JSOX_VALUE_STRING;
						if( !state->val.string ) state->val.string = output->pos;
						if( c < 128 ) (*output->pos++) = c;
						else output->pos += ConvertToUTF8( output->pos, c );
						state->val.stringLen = output->pos - state->val.string;
#ifdef DEBUG_STRING_LENGTH
						lprintf( "Update stringLen  default collcting string :%zu", state->val.stringLen );
#endif
						break; // default
					}
				}
				else switch( c )
				{
				case '`':
					// this should be a special case that passes continuation to gatherString
					// but gatherString now just gathers all strings
				case '"':
				case '\'':
					// a preceding STRING is promoted to a class name just below -- that is
					// the `Tag"..."` form -- but a preceding number or keyword can only be
					// a run-on
					if( !valueCanTagOrBeTagged( state->val.value_type ) )
						if( twoValuesNoSeparator( state ) ) break;
					// Promote a preceding word or string to a class name: this is the
					// `Tag"..."` form, which the built-in RegExp and Symbol emitters use
					// (`regex'abc'`, `sym"name"`).  See the note in the handoff -- a tagged
					// string DOES revive through the global fromProtoTypes path; it is only
					// the parser-local fromJSOX() registration that loses the payload.
					// At most two strings may be adjacent -- a class tag and its payload.  With a tag
					// already held, the promotion below is skipped and the new string simply replaced
					// the payload, so a third silently won: `["a" "b" "c"]` was ["c"].
					if( state->val.value_type == JSOX_VALUE_STRING && state->val.className ) {
						state->status = FALSE;
						if( !state->pvtError ) state->pvtError = VarTextCreate();
						vtprintf( state->pvtError, "too many strings in a row; fault while parsing; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );// fault
						break;
					}
					if( state->word == JSOX_WORD_POS_FIELD
						|| ( state->val.value_type == JSOX_VALUE_STRING
							 && !state->val.className ) ) {
						(*output->pos++) = 0;
						state->val.className = state->val.string;
						state->val.classNameLen = state->val.stringLen;
#ifdef DEBUG_CLASS_STATES
						lprintf( "Setting classname HERE (why?): %zu %.*s", state->val.stringLen, (int)state->val.stringLen, state->val.string );
#endif
					}
					state->val.string = output->pos;
					state->gatheringString = TRUE;
					state->gatheringStringFirstChar = c;
					string_status = gatherStringX( state, input->buf, &input->pos, input->size, &output->pos, c );
					//lprintf( "string gather status:%d", string_status );
					if( string_status < 0 )
						state->status = FALSE;
					else if( string_status > 0 ) {
						state->gatheringString = FALSE;
						state->val.stringLen = (output->pos - state->val.string) - 1;
#ifdef DEBUG_STRING_LENGTH
						lprintf( "Update stringLen  quoted string :%zu", state->val.stringLen );
#endif
#ifdef DEBUG_PARSING
						lprintf( "STRING5: %s %zu", state->val.string, state->val.stringLen );
#endif
					} else if( state->complete_at_end ) {
						if( !state->pvtError ) state->pvtError = VarTextCreate();
						vtprintf( state->pvtError, "End of string fail." );
						state->status = FALSE;
					}
					state->n = input->pos - input->buf;
					if( state->n > input->size ) DebugBreak();

					if( state->status ) {
						state->val.value_type = JSOX_VALUE_STRING;
						state->completedString = TRUE;
						state->word = JSOX_WORD_POS_END;
						if( state->complete_at_end ) {
							if( state->parse_context == JSOX_CONTEXT_UNKNOWN ) {
								state->completed = TRUE;
							}
						}
					}
					break;
				case '\n':
				case ' ':
				// U+00A0 is deliberately absent: it joins words rather than separating
				// them, so it is an ordinary identifier character.  It still ends a
				// number, which is handled in the number terminator below.
				case 0x2028: // LS (Line separator)
				case 0x2029: // PS (paragraph separate)
				case '\t':
				case '\r':
				case '\v':
				case '\f':
				case 0xFEFF:
					jsox_countLine( state, c, input->pos, input->buf + input->size );
					if( state->word == JSOX_WORD_POS_END ) {
						state->word = JSOX_WORD_POS_RESET;
						if( state->parse_context == JSOX_CONTEXT_UNKNOWN ) {
							state->completed = TRUE;
						}
						break;
					}
					if( state->word == JSOX_WORD_POS_AFTER_FIELD ) {
						if( state->parse_context == JSOX_CONTEXT_UNKNOWN )
							state->completed = TRUE;
						break;					
					} else if( state->word == JSOX_WORD_POS_RESET ) {
						break;
					} else if( state->word == JSOX_WORD_POS_FIELD ) {
						if( state->val.string ) {
							state->val.value_type = JSOX_VALUE_STRING;
							state->word = JSOX_WORD_POS_AFTER_FIELD;
							if( state->parse_context == JSOX_CONTEXT_UNKNOWN )
								state->completed = TRUE;
						}
					}
					else {
						recoverIdent( state, output, c );

						//state->status = FALSE;
						//if( !state->pvtError ) state->pvtError = VarTextCreate();
						//vtprintf( state->pvtError, "fault while parsing; whitespace unexpected at %" _size_f "  %" _size_f ":%" _size_f, state->n );	// fault
					}
					// skip whitespace
					//n++;
					//lprintf( "whitespace skip..." );
					break;

					//----------------------------------------------------------
					//  catch characters for true/false/null/undefined which are values outside of quotes
				case 't':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_RESET ) state->word = JSOX_WORD_POS_TRUE_1;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_INFINITY_6 ) state->word = JSOX_WORD_POS_INFINITY_7;
					else recoverIdent( state, output, c );
					break;
				case 'r':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_TRUE_1 ) state->word = JSOX_WORD_POS_TRUE_2;
					else {
						recoverIdent( state, output, c );
					}// fault
					break;
				case 'u':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_TRUE_2 ) state->word = JSOX_WORD_POS_TRUE_3;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_NULL_1 ) state->word = JSOX_WORD_POS_NULL_2;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_RESET ) state->word = JSOX_WORD_POS_UNDEFINED_1;
					else recoverIdent( state, output, c );
					break;
				case 'e':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_TRUE_3 ) {
						state->val.value_type = JSOX_VALUE_TRUE;
						state->word = JSOX_WORD_POS_END;
					}
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_FALSE_4 ) {
						state->val.value_type = JSOX_VALUE_FALSE;
						state->word = JSOX_WORD_POS_END;
					}
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_UNDEFINED_3 ) state->word = JSOX_WORD_POS_UNDEFINED_4;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_UNDEFINED_7 ) state->word = JSOX_WORD_POS_UNDEFINED_8;
					else recoverIdent( state, output, c );
					break;
				case 'n':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_RESET ) state->word = JSOX_WORD_POS_NULL_1;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_UNDEFINED_1 ) state->word = JSOX_WORD_POS_UNDEFINED_2;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_UNDEFINED_6 ) state->word = JSOX_WORD_POS_UNDEFINED_7;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_INFINITY_1 ) state->word = JSOX_WORD_POS_INFINITY_2;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_INFINITY_4 ) state->word = JSOX_WORD_POS_INFINITY_5;
					else recoverIdent( state, output, c );
					break;
				case 'd':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_UNDEFINED_2 ) state->word = JSOX_WORD_POS_UNDEFINED_3;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_UNDEFINED_8 ) { state->val.value_type = JSOX_VALUE_UNDEFINED; state->word = JSOX_WORD_POS_END; }
					else recoverIdent( state, output, c );
					break;
				case 'i':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_UNDEFINED_5 ) state->word = JSOX_WORD_POS_UNDEFINED_6;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_INFINITY_3 ) state->word = JSOX_WORD_POS_INFINITY_4;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_INFINITY_5 ) state->word = JSOX_WORD_POS_INFINITY_6;
					else recoverIdent( state, output, c );
					break;
				case 'l':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_NULL_2 ) state->word = JSOX_WORD_POS_NULL_3;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_NULL_3 ) {
						state->val.value_type = JSOX_VALUE_NULL;
						state->word = JSOX_WORD_POS_END;
					}
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_FALSE_2 ) state->word = JSOX_WORD_POS_FALSE_3;
					else recoverIdent( state, output, c );
					break;
				case 'f':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_RESET ) state->word = JSOX_WORD_POS_FALSE_1;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_UNDEFINED_4 ) state->word = JSOX_WORD_POS_UNDEFINED_5;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_INFINITY_2 ) state->word = JSOX_WORD_POS_INFINITY_3;
					else recoverIdent( state, output, c );
					break;
				case 'a':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_FALSE_1 ) state->word = JSOX_WORD_POS_FALSE_2;
					else if(state->val.value_type == JSOX_VALUE_UNSET &&  state->word == JSOX_WORD_POS_NAN_1 ) state->word = JSOX_WORD_POS_NAN_2;
					else recoverIdent( state, output, c );
					break;
				case 's':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_FALSE_3 ) state->word = JSOX_WORD_POS_FALSE_4;
					else recoverIdent( state, output, c );
					break;
				case 'I':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_RESET ) state->word = JSOX_WORD_POS_INFINITY_1;
					else recoverIdent( state, output, c );
					break;
				case 'N':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_RESET ) state->word = JSOX_WORD_POS_NAN_1;
					else if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_NAN_2 ) { state->val.value_type = state->negative ? JSOX_VALUE_NEG_NAN : JSOX_VALUE_NAN; state->negative = FALSE; state->word = JSOX_WORD_POS_END; }
					else recoverIdent( state, output, c );
					break;
				case 'y':
					if( state->val.value_type == JSOX_VALUE_UNSET && state->word == JSOX_WORD_POS_INFINITY_7 ) { state->val.value_type = state->negative ? JSOX_VALUE_NEG_INFINITY : JSOX_VALUE_INFINITY; state->negative = FALSE; state->word = JSOX_WORD_POS_END; }
					else recoverIdent( state, output, c );
					break;
					//
					//----------------------------------------------------------
				case '-':
					if( state->word == JSOX_WORD_POS_RESET ) {
						state->negative = !state->negative;
						state->signPending = TRUE;
					}
					else recoverIdent( state, output, c );
					break;
				case '+':
					// A leading '+' is a sign, not the first character of the number --
					// falling into the number gatherer below meant "+ 8" collected just
					// "+" and converted to 0, losing the value.  Consumed and ignored at
					// value start, exactly as JSOX's own parser does; anywhere else it
					// is part of an identifier.
					if( state->word != JSOX_WORD_POS_RESET ) recoverIdent( state, output, c );
					else state->signPending = TRUE;
					break;

				default:
					if( state->word == JSOX_WORD_POS_RESET && ( (c >= '0' && c <= '9') || (c == '+') || (c == '.') ) )
					{
						const char *_msg_input; // to unwind last character past number.
						// always reset this here....
						// keep it set to determine what sort of value is ready.
					beginNumber:
						if( !state->gatheringNumber ) {
							// a number can never be class-tagged, so anything already held
							// here means two values ran together
							if( state->val.value_type != JSOX_VALUE_UNSET )
								if( twoValuesNoSeparator( state ) ) break;
							state->numberFromBigInt = FALSE;
							state->numberFromDate = FALSE;
							state->numberTimeStarted = FALSE;
							state->numberTimeColons = 0;
							state->numberOffsetStarted = FALSE;
							state->numberDateClosed = FALSE;
							state->exponent = FALSE;
							state->exponent_sign = FALSE;
							state->exponent_digit = FALSE;
							state->fromHex = FALSE;
							state->val.float_result = (c == '.');
							state->val.string = output->pos;
							(*output->pos++) = c;  // terminate the string.
						}
						else
						{
					continueNumber: ;
						}
						while( (_msg_input = input->pos), ((state->n < input->size) && ( (c = GetUtfChar( &input->pos ))!= JSOX_BADUTF8)) )
						{
							newN = input->pos - input->buf;
							if( newN > input->size ) {
								break;
							}
							state->n = newN;

							//lprintf( "Number input:%s", jsox_runeText( state, c ) );
							state->col++;
							if( state->n > input->size ) DebugBreak();
							// leading zeros should be forbidden.
							if( c == '_' )
								continue;

							if( c >= '0' && c <= '9' )
							{
								// A digit still has to be legal in the radix that was written.
								// IntCreateFromTextRef stops at the first one that is not, so
								// `0b12` quietly became 1 instead of an error.  (The prefix was
								// stored lower-cased at index 1, so this only tests one case.)
								if( state->fromHex
								 && ( ( state->val.string[1] == 'b' && c > '1' )
								   || ( state->val.string[1] == 'o' && c > '7' ) ) ) {
									state->status = FALSE;
									if( !state->pvtError ) state->pvtError = VarTextCreate();
									vtprintf( state->pvtError, "fault while parsing number; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
									break;
								}
								(*output->pos++) = c;
								if( state->exponent )
									state->exponent_digit = TRUE;
							}
							// to be implemented
							// '-' and '+' belong to a date here only where ISO-8601 puts
							// them: the two separators in YYYY-MM-DD, or a zone offset once
							// ':'/'T'/'Z' has established this is a date.  Taking them
							// unconditionally swallowed them everywhere and made the
							// exponent handling below unreachable -- "123+44" silently
							// became 12344, and "1e+5" only worked by falling in here.
							// A ':' belongs to the literal only while ISO-8601 still has a place
							// for one: two in the time after the 'T', one more inside a zone
							// offset, and none at all once a 'Z' has closed it.  This took every
							// ':' without even asking whether a date was being read, so the ':'
							// that ends a key was swallowed into the number and the value after
							// it was reported as unexpected -- `map{2026-01-02:x}`, and with it
							// every Date that stringify writes as a Map key.
							else if( ( c == ':'
							         && !state->numberDateClosed
							         && ( state->numberOffsetStarted
							            ? ( state->numberTimeColons < 3 )
							            : ( state->numberTimeStarted && state->numberTimeColons < 2 ) ) )
							      || c == 'T' || c == 'Z'
							      || ( ( c == '-' || c == '+' )
							         && ( state->numberFromDate
							            || ( c == '-'
							               && ( ( output->pos - state->val.string ) == 4
							                  || ( output->pos - state->val.string ) == 7 ) ) ) ) ) {
								/* toISOString()
								var today = new Date('05 October 2011 14:48 UTC');
								console.log(today.toISOString());
								// Returns 2011-10-05T14:48:00.000Z
								*/
								(*output->pos++) = c;
								if( c == ':' )
									state->numberTimeColons++;
								else if( c == 'T' )
									state->numberTimeStarted = TRUE;
								else if( c == 'Z' )
									// a zone says the literal is finished; nothing more can join it
									state->numberDateClosed = TRUE;
								else if( state->numberTimeStarted ) {
									// a sign after the time is the offset, which carries its own ':'
									state->numberOffsetStarted = TRUE;
									state->numberTimeColons = 2;
								}
								if( c != '+' && c != '-' )
									state->numberFromDate = TRUE;
								else if( c == '-'
								       && ( ( output->pos - state->val.string ) == 5
								         || ( output->pos - state->val.string ) == 8 ) )
									// Taken by the position test just above, so it is a
									// YYYY-MM-DD separator rather than a zone offset or a
									// subtraction.  Nothing said so, and value_type is what
									// decides a date, so a date with no time came back as its
									// year with the rest dropped -- `2026-01-02` parsed as 2026.
									state->numberFromDate = TRUE;
							}
							else if( state->fromHex && state->val.string[1] == 'x'
							       && ( ( c >= 'a' && c <= 'f' ) || ( c >= 'A' && c <= 'F' ) ) ) {
								// Hex digits have to be taken before both the prefix branch just
								// below and the exponent branch after it: 'b' and 'o' introduce a
								// radix only at position 1, and 'e'/'E' mark an exponent in
								// decimal but are ordinary digits in hex.  Without this every hex
								// literal containing a letter faulted -- 0x10 parsed, 0xff did
								// not -- and 0xe fell into the exponent branch instead.
								// IntCreateFromTextRef already decodes a-f/A-F, so only the lexer
								// was ever missing them.
								(*output->pos++) = c;
							}
							else if( ( c == 'x' || c == 'b' || c =='o' || c == 'X' || c == 'B' || c == 'O')
							       && ( output->pos - state->val.string) == 1
							       && state->val.string[0] == '0' ) {
								// hex conversion.
								if( !state->fromHex ) {
									state->fromHex = TRUE;
									(*output->pos++) = c | 0x20; // force lower case.
								}
								else {
									state->status = FALSE;
									if( !state->pvtError ) state->pvtError = VarTextCreate();
									vtprintf( state->pvtError, "fault while parsing number; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
									break;
								}
							}
							else if( (c == 'e') || (c == 'E') )
							{
								if( !state->exponent ) {
									state->val.float_result = 1;
									(*output->pos++) = c;
									state->exponent = TRUE;
								}
								else {
									state->status = FALSE;
									if( !state->pvtError ) state->pvtError = VarTextCreate();
									vtprintf( state->pvtError, "fault while parsing number; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
									break;
								}
							}
							else if( c == '-' || c == '+' ) {
								if( !state->exponent ) {
									state->status = FALSE;
									if( !state->pvtError ) state->pvtError = VarTextCreate();
									vtprintf( state->pvtError, "fault while parsing number; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
									break;
								}
								else {
									if( !state->exponent_sign && !state->exponent_digit ) {
										(*output->pos++) = c;
										state->exponent_sign = 1;
									}
									else {
										state->status = FALSE;
										if( !state->pvtError ) state->pvtError = VarTextCreate();
										vtprintf( state->pvtError, "fault while parsing number; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
										break;
									}
								}
							} else if( c == 'n' ) {
								(*output->pos++) = c;
								state->numberFromBigInt = TRUE;
								_msg_input = input->pos; // consume character.
								break;
							} else if( c == '.' ) {
								if( !state->val.float_result && !state->fromHex ) {
									state->val.float_result = 1;
									(*output->pos++) = c;
								}
								else {
									state->status = FALSE;
									if( !state->pvtError ) state->pvtError = VarTextCreate();
									vtprintf( state->pvtError, "fault while parsing number; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
									break;
								}
							} else {
								// in non streaming mode; these would be required to follow
								// U+00A0 is not whitespace in JSOX -- it joins words into a single
								// identifier -- but a number has no use for it, so it ends the number.
								// It is consumed here instead of being unwound like the terminators
								// below, because handing it to the main loop would start an identifier
								// and make that two values.  (Matches jsox.mjs.)
								if( c == 160/*NBSP*/ ) {
									_msg_input = input->pos; // consume character.
									(*output->pos) = 0;
									break;
								}
								// same terminator set as jsox.mjs: whitespace, comment starters, and
								// anything that begins or ends another token.  Anything outside Latin-1 ends it
								// as well, which is how jsox.mjs opens its own collector: a number is written in
								// ASCII, so whatever that character is it belongs to the token after this one --
								// `12<U+10FFFF>` is 12 followed by that character, not a malformed number.  JSON6
								// differs here and faults on it, as json6.js does.
								if( c >= 256
									|| c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'
									|| c == 0xFEFF/*ZWNBS*/ || c == 0x2028/*LS*/ || c == 0x2029/*PS*/
									|| c == '/' || c == '#'
									|| c == ',' || c == ']' || c == '}' || c == ':'
									|| c == '{' || c == '[' || c == '"' || c == '\'' || c == '`' ) {
									// A ':' ends a number only where something can be waiting for it: a
									// key's value.  At the top level nothing is, and a completed number
									// there finishes the document's value outright, so the ':' was handed
									// back to a reader that had already stopped -- `12:30` returned 12 and
									// `03:04:05` returned 3, the rest of the text dropped without a word.
									// Whoever writes that means a time, which needs its date; RFC 3339 has
									// no time-only form.  (Matches jsox.mjs.)
									if( c == ':' && state->parse_context == JSOX_CONTEXT_UNKNOWN ) {
										state->status = FALSE;
										if( !state->pvtError ) state->pvtError = VarTextCreate();
										vtprintf( state->pvtError, "fault while parsing; ':' has no field name to follow at this level; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
										break;
									}
									//lprintf( "Non numeric character received; push the value we have" );
									(*output->pos) = 0;
									break;
								}
								else {
									// Whether a stray character ends the number quietly or faults turns on
									// whether more text is still coming, not on where in the document the number
									// sits -- the rule json6.js and jsox.mjs both use.  Keyed to the context
									// instead, a trailing letter at the top level just finished the value and the
									// rest of the text was dropped without a word: `14g` returned 14 and `.05x23`
									// returned 0.05, where both JS parsers fault.  A caller that never sets the
									// flag -- the node addon's one-shot JSOX.parse among them -- is still lenient
									// here; making it say so turns on the rest of complete_at_end too, which that
									// parser is not ready for (an unterminated string, a top-level class name).
									if( !state->complete_at_end ) {
										(*output->pos) = 0;
										break;
									}
									else {
										state->status = FALSE;
										if( !state->pvtError ) state->pvtError = VarTextCreate();
										vtprintf( state->pvtError, "fault while parsing number; '%s' unexpected at %" _size_f "  %" _size_f ":%" _size_f, jsox_runeText( state, c ), state->n, state->line, state->col );
										break;
									}
								}
							}
						}
						if( input ) {
							state->col -= input->pos - _msg_input;
							input->pos = _msg_input;
							state->n = (input->pos - input->buf);
							if( state->n > input->size ) DebugBreak();
						}
						//LogBinary( (uint8_t*)output->buf, output->size );
						if( input && (!state->complete_at_end) && state->n == input->size )
						{
							//lprintf( "completion mode is not end of string; and at end of string" );
							state->gatheringNumber = TRUE;
						}
						else
						{
							(*output->pos++) = 0;
							state->val.stringLen = (output->pos - state->val.string) - 1;
#ifdef DEBUG_STRING_LENGTH
							lprintf( "Update stringLen  extra nul :%zu", state->val.stringLen );
#endif
#ifdef DEBUG_PARSING
							lprintf( "STRING6: %s %zu", state->val.string, state->val.stringLen );
#endif
							state->gatheringNumber = FALSE;
							//lprintf( "result with number:%s", state->val.string );

							// The sign has to be in the text for a BigInt -- see the same move in
							// the flush path above, which explains why it cannot be collected with
							// the digits in the first place.  It happens here, ahead of the
							// conversion, because the conversion clears `negative` on its way past.
							if( state->numberFromBigInt && state->negative ) {
								size_t copy = state->val.stringLen + 1;
								while( copy-- ) state->val.string[copy + 1] = state->val.string[copy];
								state->val.string[0] = '-';
								state->val.stringLen++;
								output->pos++;
								state->negative = FALSE;
							}
							if( state->val.float_result )
							{
								CTEXTSTR endpos;
								state->val.result_d = FloatCreateFromText( state->val.string, &endpos );
								if( state->negative ) { state->val.result_d = -state->val.result_d; state->negative = FALSE; }
							}
							else
							{
								state->val.result_n = IntCreateFromText( state->val.string );
								if( state->negative ) { state->val.result_n = -state->val.result_n; state->negative = FALSE; }
							}
							if( state->numberFromDate )
								state->val.value_type = JSOX_VALUE_DATE;
							else if( state->numberFromBigInt )
								state->val.value_type = JSOX_VALUE_BIGINT;
							else
								state->val.value_type = JSOX_VALUE_NUMBER;
							if( state->parse_context == JSOX_CONTEXT_UNKNOWN ) {
								state->completed = TRUE;
							}
						}
					}
					else
					{
						recoverIdent( state, output, c );
					}
					break; // default
				}
				break; // default of high level switch
			}
			if( state->gatheringString )
				goto gatherStringInput;
			// got a completed value; skip out
			if( state->completed ) {
				if( state->word == JSOX_WORD_POS_END || state->completedString ) {
					state->word = JSOX_WORD_POS_RESET;
				}
				break;
			}
		}
		//lprintf( "at end... %d %d comp:%d", state->n, input->size, state->completed );
		if( input ) {
			if( state->n >= input->size ) {
				if( input->tempBuf )
					Deallocate( CPOINTER, input->buf );

				DeleteFromSet( JSOX_PARSE_BUFFER, state->parseBuffers, input );
				if( state->gatheringString
				    || ( state->val.string && state->parse_context == JSOX_CONTEXT_UNKNOWN && !state->completedString )
					|| state->gatheringNumber
					|| state->parse_context == JSOX_CONTEXT_OBJECT_FIELD
					|| state->word == JSOX_WORD_POS_FIELD ) {
					//lprintf( "output is still incomplete? " );
					PrequeLink( state->outQueue, output );
					retval = 0;
				}
				else {
					PushLink( state->outBuffers, output );
					if( state->parse_context == JSOX_CONTEXT_UNKNOWN
					  && ( state->val.value_type != JSOX_VALUE_UNSET
					     || state->elements[0]->Cnt ) ) {
						if( state->word == JSOX_WORD_POS_END ) {
							state->word = JSOX_WORD_POS_RESET;
						}
						state->completed = TRUE;
						retval = 1;
					}
				}
				//lprintf( "Is complete already?%d", state->completed );
			}
			else {
				// put these back into the stack.
				//lprintf( "put buffers back into queues..." );
				PrequeLink( state->inBuffers, input );
				PrequeLink( state->outQueue, output );
				retval = 2;  // if returning buffers, then obviously there's more in this one.
			}
		}
		if( state->completed )
			break;
	} // while DequeInput

	if( !state->status ) {
		// some error condition; cannot resume parsing.
		return -1;
	}

	if( state->completed ) {
		if( state->val.value_type != JSOX_VALUE_UNSET ) {
			pushValue( state, state->elements, &state->val );
			JSOX_RESET_STATE_VAL();
			if( !retval )
			retval = 1;
		}
		state->completed = FALSE;
	}
	// That pushValue is the top-level value's, and it runs after the status check above,
	// so anything it rejects had no way to be reported -- the caller got retval 1 and the
	// half-built value as though it had parsed.  A nested value pushes earlier in the loop
	// and so was caught; only the outermost one could slip through.
	if( !state->status )
		return -1;
	return retval;
}

PNVDATALIST jsox_parse_get_data( struct jsox_parse_state *state ) {
	PDATALIST *result = state->elements;
	EnterCriticalSec( &jxpsd.cs_states );
	state->elements = GetFromSet( PDATALIST, &jxpsd.dataLists );// CreateDataList( sizeof( state->val ) );
	if( !state->elements[0] ) state->elements[0] = (PDATALIST)DequeLinkNL( &jxpsd.elementDataLists );
	LeaveCriticalSec( &jxpsd.cs_states );
	if( !state->elements[0] ) {
		state->elements[0] = CreateDataList( sizeof( state->val ) );
		//lprintf( "CreateDataList1 : %p", state->elements[0] );
	}
	return result[0];
}

const char *jsox_get_parse_buffer( struct jsox_parse_state *pState, const char *buf ) {
	int idx;
	PJSOX_PARSE_BUFFER buffer;
	for( idx = 0; ; idx-- )
		while( ( buffer = (PJSOX_PARSE_BUFFER)PeekLinkEx( pState->outBuffers, idx ) ) ) {
			if( !buffer ) break;
			if( ((uintptr_t)buf) >= ((uintptr_t)buffer->buf) && ((uintptr_t)buf) < ((uintptr_t)buffer->pos) )
				return buffer->buf;
		}
	lprintf( "FAILED TO FIND BUFFER TO RETURN" );
	return NULL;
}

void _jsox_dispose_message( PDATALIST *msg_data )
{
	//static int level;
	struct jsox_value_container *val;
	INDEX idx;
	if( !msg_data ) return;
	//level++;
	//if( level > 100 ) DebugBreak();
	DATA_FORALL( (*msg_data), idx, struct jsox_value_container*, val )
	{
		// names and string buffers for JSON parsed values in a single buffer
		// associated with the root message.
		//if( val->name ) Release( val->name );
		//if( val->string ) Release( val->string );
		if( val->contains )
			_jsox_dispose_message( val->_contains );
	}
	// quick method
	EnterCriticalSec( &jxpsd.cs_states );
	msg_data[0]->Cnt = 0;
	if( GetQueueLength( jxpsd.elementDataLists ) > 64 ) 
		Release( msg_data[0] );
	else
		EnqueLinkNL( &jxpsd.elementDataLists, (POINTER)msg_data[0] );
	//lprintf( "Drop DataList(clearing list holder) : %p %p", msg_data, msg_data[0] );

	msg_data[0] = NULL;
	DeleteFromSet( PDATALIST, jxpsd.dataLists, msg_data );
	LeaveCriticalSec( &jxpsd.cs_states );
	//level--;
}

static uintptr_t jsox_FindDataList( void*p, uintptr_t psv ) {
	//lprintf( "Compare list: %p %p with %p", p, ((PPDATALIST)p)[0], (PDATALIST)psv );
	if( ((PPDATALIST)p)[0] == (PDATALIST)psv )
		return (uintptr_t)p;
	return 0;
}

static PLINKQUEUE dispose_queue;
static PTHREAD dispose_thread;
static uintptr_t jsox_dispose_thread( PTHREAD thread ) {
	PNVDATALIST msg_data;
	while( 1 ) {
		while( ( msg_data = (PNVDATALIST)DequeLink( &dispose_queue ) ) ) {
			uintptr_t actual = ForAllInSet( PDATALIST, jxpsd.dataLists, jsox_FindDataList, (uintptr_t)msg_data );
			//lprintf( "Disposing message: %p %p", msg_data, actual );
			if( actual )
				_jsox_dispose_message( (PDATALIST*)actual );
			else
				lprintf( "Failed to find message to dispose (not from JSOX parsing?) %p", msg_data );
		}
		WakeableSleep( 100000 );
	}
	return 0;
}


void jsox_dispose_message( PDATALIST *msg_data ) {
	if( !dispose_queue ) dispose_queue = CreateLinkQueue();
	EnqueLink( &dispose_queue, (POINTER)(msg_data[0]) );
	if( !dispose_thread ) dispose_thread = ThreadTo( jsox_dispose_thread, 0 );
	else                  WakeThread( dispose_thread );
}



void jsox_parse_clear_state( struct jsox_parse_state *state ) {
	if( state ) {
		PJSOX_PARSE_BUFFER buffer;
		// a fault left behind on the previous message would otherwise have the next
		// fault's text appended to it, and its buffer would never be reclaimed
		if( state->pvtError ) VarTextDestroy( &state->pvtError );
		while( ( buffer = (PJSOX_PARSE_BUFFER)PopLink( state->outBuffers ) ) ) {
			Deallocate( const char *, buffer->buf );
			DeleteFromSet( JSOX_PARSE_BUFFER, state->parseBuffers, buffer );
		}
		while( ( buffer = (PJSOX_PARSE_BUFFER)DequeLinkNL( state->inBuffers ) ) )
			DeleteFromSet( JSOX_PARSE_BUFFER, state->parseBuffers, buffer );
		while( ( buffer = (PJSOX_PARSE_BUFFER)DequeLinkNL( state->outQueue ) ) ) {
			Deallocate( const char*, buffer->buf );
			DeleteFromSet( JSOX_PARSE_BUFFER, state->parseBuffers, buffer );
		}
		DeleteFromSet( PLINKQUEUE, jxpsd.linkQueues, state->inBuffers );
		//DeleteLinkQueue( &state->inBuffers );
		DeleteFromSet( PLINKQUEUE, jxpsd.linkQueues, state->outQueue );
		//DeleteLinkQueue( &state->outQueue );
		DeleteFromSet( PLINKSTACK, jxpsd.linkStacks, state->outBuffers );
		//DeleteLinkStack( &state->outBuffers );
		{
			char* buf;
			INDEX idx;
			PJSOX_CLASS cls;
			LIST_FORALL( state->outValBuffers[0], idx, char*, buf ) {
				Deallocate( char*, buf );
				SetLink( state->outValBuffers, idx, NULL ); // maybe it was saved?
			}
			DeleteFromSet( PLIST, jxpsd.listSet, state->outValBuffers );

			LIST_FORALL( state->classes, idx, PJSOX_CLASS, cls ) {
				DeleteFromSet( JSOX_CLASS, &state->classPool, cls );
				SetLink( &state->classes, idx, NULL );
			}
			jsox_class_index_reset( state );
			//DeleteList( &state->outValBuffers );
		}
		state->status = TRUE;
		state->parse_context = JSOX_CONTEXT_UNKNOWN;
		state->word = JSOX_WORD_POS_RESET;
		state->n = 0;
		state->col = 0; // counted as each character is taken; the first lands on 1
		state->line = 1;
		state->gatheringString = FALSE;
		state->gatheringNumber = FALSE;
		state->val.value_type = JSOX_VALUE_UNSET;
		state->val.string = NULL;
		{
			PDATALIST *result = state->elements;
			//lprintf( "elements is something %p %p", result, result[0] );
			// ininitialize a blank list...
			state->elements = GetFromSet( PDATALIST, &jxpsd.dataLists );// CreateDataList( sizeof( state->val ) );
			if( !state->elements[0] ) state->elements[0] = (PDATALIST)DequeLinkNL( &jxpsd.elementDataLists );
			if( !state->elements[0] ) {
				state->elements[0] = CreateDataList( sizeof( state->val ) );
				//lprintf( "CreateDataList2 : %p", state->elements[0] );
			} 
			//lprintf( "set state new message: %p %p (from state elements)", state->elements, state->elements[0] );
			jsox_dispose_message( result );
		}
	}
}

PTEXT jsox_parse_get_error( struct jsox_parse_state *state ) {
	if( !state )
		state = jxpsd.last_parse_state;
	if( !state )
		return NULL;
	if( state->pvtError ) {
		PTEXT error = VarTextGet( state->pvtError );
		return error;
	}
	return NULL;
}

void jsox_parse_dispose_state( struct jsox_parse_state **ppState ) {
	struct jsox_parse_state *state = (*ppState);
	struct jsox_parse_context *old_context;
	PJSOX_PARSE_BUFFER buffer;
	EnterCriticalSec( &jxpsd.cs_states );
	// The error text is created on demand at the first fault and lives on the state.
	// This state is about to go back to jxpsd.parseStates, where jsox_state_init() will
	// set pvtError to NULL on its next life, so anything left here is lost for good --
	// which leaked a VARTEXT per failed parse, and a caller handed malformed input in a
	// loop grew the process without bound.
	if( state->pvtError ) VarTextDestroy( &state->pvtError );
	jsox_class_index_reset( state );
	_jsox_dispose_message( state->elements );
	
	while( ( buffer = (PJSOX_PARSE_BUFFER)PopLink( state->outBuffers ) ) ) {
		Deallocate( const char *, buffer->buf );
		DeleteFromSet( JSOX_PARSE_BUFFER, state->parseBuffers, buffer );
	}
	{
		char* buf;
		INDEX idx;
		LIST_FORALL( state->outValBuffers[0], idx, char*, buf ) {
			Release( buf );
			SetLink( state->outValBuffers, idx, NULL ); // maybe it was saved?
		}
		DeleteFromSet( PLIST, jxpsd.listSet, state->outValBuffers );
		//DeleteList( &state->outValBuffers );
	}
	while( ( buffer = (PJSOX_PARSE_BUFFER)DequeLinkNL( state->inBuffers ) ) )
		DeleteFromSet( JSOX_PARSE_BUFFER, state->parseBuffers, buffer );
	state->val.string = NULL; 
	while( ( buffer = (PJSOX_PARSE_BUFFER)DequeLinkNL( state->outQueue ) ) ) {
		Deallocate( const char*, buffer->buf );
		DeleteFromSet( JSOX_PARSE_BUFFER, state->parseBuffers, buffer );
	}
	DeleteFromSet( PLINKQUEUE, jxpsd.linkQueues, state->inBuffers );
	//DeleteLinkQueue( &state->inBuffers );
	DeleteFromSet( PLINKQUEUE, jxpsd.linkQueues, state->outQueue );
	//DeleteLinkQueue( &state->outQueue );
	DeleteFromSet( PLINKSTACK, jxpsd.linkStacks, state->outBuffers );
	//DeleteLinkStack( &state->outBuffers );
	DeleteFromSet( JSOX_PARSE_CONTEXT, state->parseContexts, state->context );

	while( (old_context = (struct jsox_parse_context *)PopLink( state->context_stack )) ) {
		//lprintf( "warning unclosed contexts...." );
		// A document that ended inside an object or array leaves the enclosing levels'
		// accumulators parked on their contexts, since the close that would have
		// restored them never came.  Only state->elements -- the innermost -- is
		// disposed above, so every unclosed level dropped its datalist: one block per
		// level per failed parse, which is what grew the heap through a run of bad
		// documents.
		if( old_context->elements ) _jsox_dispose_message( old_context->elements );
		DeleteFromSet( JSOX_PARSE_CONTEXT, state->parseContexts, old_context );
	}
	if( state->context_stack )
		DeleteFromSet( PLINKSTACK, jxpsd.linkStacks, state->context_stack );
		//DeleteLinkStack( &state->context_stack );
	{
		// the classes themselves live in classPool, which goes away just below
		INDEX idx;
		PJSOX_CLASS cls;
		LIST_FORALL( state->classes, idx, PJSOX_CLASS, cls )
			SetLink( &state->classes, idx, NULL );
		DeleteList( &state->classes );
	}
	DeleteSetEx( JSOX_CLASS, &state->classPool );
	DeleteSetEx( JSOX_CLASS_FIELD, &state->class_fields );
	DeleteSetEx( JSOX_PARSE_CONTEXT, &state->parseContexts );
	DeleteSetEx( JSOX_PARSE_BUFFER, &state->parseBuffers );
	DeleteFromSet( JSOX_PARSE_STATE, jxpsd.parseStates, state );
	LeaveCriticalSec( &jxpsd.cs_states );
	//Deallocate( struct jsox_parse_state *, state );
	(*ppState) = NULL;
}

LOGICAL jsox_parse_message( const char * msg
	, size_t msglen
	, PDATALIST *_msg_output ) {
	struct jsox_parse_state *state = jsox_begin_parse();
	//static struct jsox_parse_state *_state;
	state->complete_at_end = TRUE;
	int result = jsox_parse_add_data( state, msg, msglen );
	if( jxpsd._state ) jsox_parse_dispose_state( &jxpsd._state );
	if( result > 0 ) {
		(*_msg_output) = jsox_parse_get_data( state );
		jxpsd._state = state;
		//jsox_parse_dispose_state( &state );
		return TRUE;
	}
	(*_msg_output) = NULL;
	jxpsd.last_parse_state = state;
	jxpsd._state = state;
	return FALSE;
}

struct jsox_parse_state *jsox_get_message_parser( void ) {
	return jxpsd._state;
}

static void stepPath( const char **path ) {
	int skipped;
	do {
		skipped = 0;
		switch( path[0][0] ) {
		case '.':
		case '/':
		case '\\':
		case ' ':
			path[0]++;
			skipped = 1;
			break;
		}

	} while( skipped );
}



struct jsox_value_container *jsox_get_parsed_array_value( struct jsox_value_container *val, const char *path
	, void( *callback )(uintptr_t psv, struct jsox_value_container *val), uintptr_t psv
) {
	if( path[0] == '[' )
		path++;
	int64_t index = IntCreateFromTextRef( &path );
	if( path[0] == ']' )
		path++;
	struct jsox_value_container * member = (struct jsox_value_container*)GetDataItem( &val->contains, (int)index );
	stepPath( &path );
	if( !path[0] ) {
		callback( psv, member );
		return member;
	}
	else {
		if( member->value_type == JSOX_VALUE_ARRAY ) {
			return jsox_get_parsed_array_value( member, path, callback, psv );
		}
		else if( member->value_type == JSOX_VALUE_OBJECT ) {
			return jsox_get_parsed_object_value( member, path, callback, psv );
		}
		else {
			lprintf( "Path across pimitive value...." );
		}
	}
	return NULL;
}

struct jsox_value_container *jsox_get_parsed_object_value( struct jsox_value_container *val, const char *path
	, void( *callback )(uintptr_t psv, struct jsox_value_container *val), uintptr_t psv
) {
	INDEX idx;
	struct jsox_value_container * member;
	DATA_FORALL( val->contains, idx, struct jsox_value_container *, member ) {
		if( StrCmpEx( member->name, path, member->nameLen ) == 0 ) {
			const char *subpath = path + member->nameLen;
			stepPath( &subpath );
			if( !subpath[0] ) {
				callback( psv, member );
				return member;
			}
			else {
				if( member->value_type == JSOX_VALUE_ARRAY ) {
					return jsox_get_parsed_array_value( member, subpath, callback, psv );
				}
				else if( member->value_type == JSOX_VALUE_OBJECT ) {
					return jsox_get_parsed_object_value( member, subpath, callback, psv );
				}
				else {
					lprintf( "Path across pimitive value...." );
				}
			}
		}
	}
	return NULL;
}

struct jsox_value_container *jsox_get_parsed_value( PNVDATALIST pdlMessage, const char *path
	, void( *callback )(uintptr_t psv, struct jsox_value_container *val), uintptr_t psv
) {
	INDEX idx;
	struct jsox_value_container * val;
	DATA_FORALL( pdlMessage, idx, struct jsox_value_container *, val ) {
		if( !path || !path[0] ) {
			callback( psv, val );
			return val;
		}
		if( val->value_type == JSOX_VALUE_OBJECT ) {
			return jsox_get_parsed_object_value( val, path, callback, psv );
		}
		else if( val->value_type == JSOX_VALUE_ARRAY ) {
			return jsox_get_parsed_array_value( val, path, callback, psv );
		}
		else {
			if( path && path[0] ) {
				lprintf( "Error; path across a primitive value" );
			}
		}
	}
	return NULL;
}



#undef GetUtfChar
#undef __GetUtfChar
#undef _zero

#ifdef __cplusplus
} } SACK_NAMESPACE_END
#endif



